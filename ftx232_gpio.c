#include <linux/gpio/driver.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/usb.h>

#define SET_BITMODE_REQUEST 0x0B
#define BITMODE_MPSSE 0x200
#define BITMODE_RESET 0x0
#define USB_TIMEOUT 1000

enum mpsse_opcode {
	SET_LOW_PORT = 0x80,
	READ_LOW_PORT = 0x81,
	SET_HIGH_PORT = 0x82,
	READ_HIGH_PORT = 0x83,
	BAD_COMMAND = 0xEE
};

struct ftx232_dev {
	struct usb_device *udev;
	struct usb_interface *intf;
	struct gpio_chip gpio;
	unsigned int write_pipe;
	unsigned int read_pipe;
	unsigned int ctrl_pipe;
	int rx_len;
	uint8_t *rx_buf;
	uint8_t *tx_buf;
	struct urb *rx_urb;
	struct urb *tx_urb;
	struct mutex gpio_lock;
	uint16_t gpio_direction;
	uint16_t gpio_data;
	bool gpio_used;
};

static int ftx232_set_bitmode(struct ftx232_dev *ftx232, uint16_t bitmode)
{
	uint16_t index =
		ftx232->intf->cur_altsetting->desc.bInterfaceNumber + 1;
	return usb_control_msg(ftx232->udev, ftx232->ctrl_pipe,
			       SET_BITMODE_REQUEST,
			       USB_TYPE_VENDOR | USB_RECIP_DEVICE | USB_DIR_OUT,
			       bitmode, index, NULL, 0, USB_TIMEOUT);
}

static int ftx232_test(struct ftx232_dev *ftx232)
{
	int act_len = 0, ret;

	ftx232->tx_buf[0] = BAD_COMMAND;

	ret = usb_bulk_msg(ftx232->udev, ftx232->write_pipe, ftx232->tx_buf, 1,
			   &act_len, USB_TIMEOUT);
	if (ret < 0) {
		dev_err(&ftx232->intf->dev,
			"Error while sending test command: %d\n", ret);
		return ret;
	}

	ret = usb_bulk_msg(ftx232->udev, ftx232->read_pipe, ftx232->rx_buf,
			   ftx232->rx_len, &act_len, USB_TIMEOUT);
	if (ret < 0) {
		dev_err(&ftx232->intf->dev,
			"Error while receiving test response: %d\n", ret);
		return ret;
	}

	if (ftx232->rx_buf[2] == 0xFA && ftx232->rx_buf[3] != BAD_COMMAND) {
		dev_err(&ftx232->intf->dev, "Unexpected MPSSE response\n");
		ret = -ENODEV;
	}

	return ret;
}

static int ftx232_pin_set_direction(struct gpio_chip *gc, unsigned int offset,
				    int direction, int value)
{
	struct ftx232_dev *ftx232 = gpiochip_get_data(gc);
	int act_len = 0, ret;

	mutex_lock(&ftx232->gpio_lock);

	if (direction == GPIO_LINE_DIRECTION_OUT)
		ftx232->gpio_direction |= 1 << offset;
	else
		ftx232->gpio_direction &= ~(1 << offset);

	if (value)
		ftx232->gpio_data |= 1 << offset;
	else
		ftx232->gpio_data &= ~(1 << offset);

	if (offset > 3) {
		ftx232->tx_buf[0] = SET_HIGH_PORT;
		ftx232->tx_buf[1] = (ftx232->gpio_data >> 4) & 0xFF;
		ftx232->tx_buf[2] = (ftx232->gpio_direction >> 4) & 0xFF;
	} else {
		ftx232->tx_buf[0] = SET_LOW_PORT;
		ftx232->tx_buf[1] = (ftx232->gpio_data & 0xF) << 4;
		ftx232->tx_buf[2] = (ftx232->gpio_direction & 0xF) << 4;
	}

	ret = usb_bulk_msg(ftx232->udev, ftx232->write_pipe, ftx232->tx_buf, 3,
			   &act_len, USB_TIMEOUT);

	mutex_unlock(&ftx232->gpio_lock);

	return ret;
}

static int ftx232_get_direction(struct gpio_chip *gc, unsigned int offset)
{
	struct ftx232_dev *ftx232 = gpiochip_get_data(gc);

	return (ftx232->gpio_direction & 1 << offset) == 0 ? GPIO_LINE_DIRECTION_IN :
							GPIO_LINE_DIRECTION_OUT;
}

static int ftx232_set_input(struct gpio_chip *gc, unsigned int offset)
{
	return ftx232_pin_set_direction(gc, offset, GPIO_LINE_DIRECTION_IN, 0);
}

static int ftx232_set_output(struct gpio_chip *gc, unsigned int offset,
				 int value)
{
	return ftx232_pin_set_direction(gc, offset, GPIO_LINE_DIRECTION_OUT,
					value);
}

static int ftx232_port_read(struct ftx232_dev *ftx232, enum mpsse_opcode opcode)
{
	ftx232->tx_buf[0] = (uint8_t)opcode;
	int act_len = 0, ret;

	ret = usb_bulk_msg(ftx232->udev, ftx232->write_pipe, ftx232->tx_buf, 1,
			   &act_len, USB_TIMEOUT);
	if (ret < 0) {
		dev_err(&ftx232->intf->dev,
			"Error while sending pin read request\n");
		return ret;
	}

	ret = usb_bulk_msg(ftx232->udev, ftx232->read_pipe, ftx232->rx_buf,
			   ftx232->rx_len, &act_len, USB_TIMEOUT);
	if (ret < 0) {
		dev_err(&ftx232->intf->dev,
			"Error while receiving pin read response\n");
		return ret;
	}

	if (act_len == 3)
		return ftx232->rx_buf[2];

	dev_err(&ftx232->intf->dev,
		"Unexpected response for pin read request\n");
	return -EIO;
}

static int ftx232_get_multiple(struct gpio_chip *gc, unsigned long *mask,
				   unsigned long *bits)
{
	struct ftx232_dev *ftx232 = gpiochip_get_data(gc);
	int ret;

	if (*mask & 0xFF0) {
		ret = ftx232_port_read(ftx232, READ_HIGH_PORT);
		if (ret < 0)
			return ret;
		*bits |= ret << 4;
	}

	if (*mask & 0xF) {
		ret = ftx232_port_read(ftx232, READ_LOW_PORT);
		if (ret < 0)
			return ret;
		*bits |= (ret >> 4) & 0xF;
	}

	*bits &= *mask;
	return 0;
}

static int ftx232_get(struct gpio_chip *gc, unsigned int offset)
{
	unsigned long mask = 1 << offset;
	unsigned long bits = 0;

	int ret = ftx232_get_multiple(gc, &mask, &bits);
	if (ret < 0)
		return ret;

	return bits > 0;
}

static void ftx232_port_write(struct ftx232_dev *ftx232,
			      enum mpsse_opcode opcode, uint8_t value,
			      uint8_t direction)
{
	int act_len = 0;

	ftx232->tx_buf[0] = opcode;
	ftx232->tx_buf[1] = value;
	ftx232->tx_buf[2] = direction;

	if (usb_bulk_msg(ftx232->udev, ftx232->write_pipe, ftx232->tx_buf, 3,
			 &act_len, USB_TIMEOUT))
		dev_err(&ftx232->intf->dev,
			"Error while sending pin write request\n");
}

static void ftx232_set_multiple(struct gpio_chip *gc, unsigned long *mask,
				    unsigned long *bits)
{
	struct ftx232_dev *ftx232 = gpiochip_get_data(gc);

	mutex_lock(&ftx232->gpio_lock);

	uint16_t mask_val = (uint16_t)*mask;
	uint16_t bits_val = (uint16_t)*bits;
	ftx232->gpio_data = (mask_val & bits_val) | (ftx232->gpio_data & ~mask_val);

	if (*mask & 0xFF0) {
		uint8_t high_byte = (ftx232->gpio_data >> 4) & 0xFF;
		uint8_t direction = (ftx232->gpio_direction >> 4) & 0xFF;
		ftx232_port_write(ftx232, SET_HIGH_PORT, high_byte, direction);
	}

	if (*mask & 0xF) {
		uint8_t low_byte = (ftx232->gpio_data & 0xF) << 4;
		uint8_t direction = (ftx232->gpio_direction & 0xF) << 4;
		ftx232_port_write(ftx232, SET_LOW_PORT, low_byte, direction);
	}

	mutex_unlock(&ftx232->gpio_lock);
}

static void ftx232_set(struct gpio_chip *gc, unsigned int offset, int value)
{
	unsigned long mask = 1 << offset;
	unsigned long bits = value << offset;

	ftx232_set_multiple(gc, &mask, &bits);
}

static int ftdi_request(struct gpio_chip *gc, unsigned int offset)
{
	struct ftx232_dev *ftx232 = gpiochip_get_data(gc);
	int result;

	mutex_lock(&ftx232->gpio_lock);
	if (!ftx232->gpio_used) {
		/* Set default pin states, as we cannot get them from device */
		ftx232->gpio_direction = 0x00;
		ftx232->gpio_data = 0x00;
		result = ftdi_set_cbus_pins(port);
		if (result) {
			mutex_unlock(&priv->gpio_lock);
			return result;
		}

		priv->gpio_used = true;
	}
	mutex_unlock(&priv->gpio_lock);

	return 0;
}

static void ftx232_write_cb(struct urb *urb)
{
}

static uint8_t init_config[] = { SET_LOW_PORT, 0, 0, SET_HIGH_PORT, 0, 0 };

static int ftx232_init(struct ftx232_dev *ftx232)
{
	usb_fill_bulk_urb(ftx232->tx_urb, ftx232->udev, ftx232->write_pipe,
			  init_config, 6, ftx232_write_cb, ftx232);
	return usb_submit_urb(ftx232->tx_urb, GFP_KERNEL);
}

static int ftx232_probe(struct usb_interface *intf,
			const struct usb_device_id *id)
{
	struct usb_device *udev = interface_to_usbdev(intf);
	struct usb_endpoint_descriptor *in, *out;
	struct ftx232_dev *ftx232;
	int ret;

	ret = usb_find_common_endpoints(intf->cur_altsetting, &in, &out, NULL,
					NULL);
	if (ret) {
		dev_err(&intf->dev, "Interface has no usable endpoints\n");
		return ret;
	}

	ftx232 =
		devm_kzalloc(&udev->dev, sizeof(struct ftx232_dev), GFP_KERNEL);
	if (!ftx232)
		return -ENOMEM;

	mutex_init(&ftx232->gpio_lock);

	ftx232->udev = udev;
	ftx232->intf = intf;
	ftx232->rx_len = usb_endpoint_maxp(in);

	ftx232->rx_buf = devm_kzalloc(&udev->dev, ftx232->rx_len, GFP_KERNEL);
	if (!ftx232->rx_buf) {
		ret = -ENOMEM;
		goto error_rx_buf_alloc;
	}

	ftx232->tx_buf =
		devm_kzalloc(&udev->dev, usb_endpoint_maxp(out), GFP_KERNEL);
	if (!ftx232->tx_buf) {
		ret = -ENOMEM;
		goto error_tx_buf_alloc;
	}

	ftx232->rx_urb = usb_alloc_urb(0, GFP_KERNEL);
	if (!ftx232->rx_urb) {
		ret = -ENOMEM;
		goto error_rx_urb_alloc;
	}

	ftx232->tx_urb = usb_alloc_urb(0, GFP_KERNEL);
	if (!ftx232->tx_urb) {
		ret = -ENOMEM;
		goto error_tx_urb_alloc;
	}

	ftx232->ctrl_pipe = usb_sndctrlpipe(udev, 0);
	ftx232->write_pipe = usb_sndbulkpipe(udev, usb_endpoint_num(out));
	ftx232->read_pipe = usb_rcvbulkpipe(udev, usb_endpoint_num(in));

	usb_set_intfdata(intf, ftx232);

	ret = ftx232_set_bitmode(ftx232, BITMODE_RESET);
	if (ret < 0) {
		dev_err(&intf->dev, "Failed to reset the device: %d\n", ret);
		goto error_device_setup_failed;
	}

	ret = ftx232_set_bitmode(ftx232, BITMODE_MPSSE);
	if (ret < 0) {
		dev_err(&intf->dev, "Failed to set MPSSE mode: %d\n", ret);
		goto error_device_setup_failed;
	}

	ret = ftx232_test(ftx232);
	if (ret < 0) {
		dev_err(&intf->dev, "MPSSE test failed: %d\n", ret);
		goto error_device_setup_failed;
	}

	ftx232_init(ftx232);

	ftx232->gpio.label = udev->serial;
	ftx232->gpio.ngpio = 12;
	ftx232->gpio.base = -1;
	ftx232->gpio.can_sleep = true;
	ftx232->gpio.owner = THIS_MODULE;
	ftx232->gpio.parent = &intf->dev;
	ftx232->gpio.get_direction = ftx232_get_direction;
	ftx232->gpio.direction_input = ftx232_set_input;
	ftx232->gpio.direction_output = ftx232_set_output;
	ftx232->gpio.get = ftx232_get;
	ftx232->gpio.get_multiple = ftx232_get_multiple;
	ftx232->gpio.set = ftx232_set;
	ftx232->gpio.set_multiple = ftx232_set_multiple;
	ftx232->gpio.request = ftx232_request;

	return devm_gpiochip_add_data(&intf->dev, &ftx232->gpio, ftx232);

error_device_setup_failed:
	usb_free_urb(ftx232->tx_urb);

error_tx_urb_alloc:
	usb_free_urb(ftx232->rx_urb);

error_rx_urb_alloc:
	devm_kfree(&udev->dev, ftx232->tx_buf);

error_tx_buf_alloc:
	devm_kfree(&udev->dev, ftx232->rx_buf);

error_rx_buf_alloc:
	devm_kfree(&udev->dev, ftx232);

	return ret;
}

static void ftx232_disconnect(struct usb_interface *intf)
{
	struct ftx232_dev *ftx232 = usb_get_intfdata(intf);

	usb_kill_urb(ftx232->tx_urb);
	usb_kill_urb(ftx232->rx_urb);
}

static const struct usb_device_id ftx232_id_table[] = {
	{ USB_DEVICE(0x0403, 0x6010) },
	{}
};

MODULE_DEVICE_TABLE(usb, ftx232_id_table);

static struct usb_driver ftx232_gpio_driver = { .name = "ftx232_gpio",
						.probe = ftx232_probe,
						.disconnect = ftx232_disconnect,
						.id_table = ftx232_id_table };

module_usb_driver(ftx232_gpio_driver);

MODULE_AUTHOR("Krzysztof Bak <kernel@itachi.pl>");
MODULE_DESCRIPTION("GPIO driver for FTx232 chip family");
MODULE_LICENSE("GPL v2");
