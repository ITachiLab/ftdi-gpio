// SPDX-License-Identifier: GPL-2.0
/*
 * ftx232_gpio - GPIO driver for FTx232 chip family.
 *
 * Copyright (C) 2026 Krzysztof Bak <kernel@itachi.pl>
 */

#include <linux/gpio/driver.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/usb.h>

#define USB_TIMEOUT 1000

#define SET_OPCODE(o) (o) > 3 ? SET_HIGH_PORT : SET_LOW_PORT

enum mpsse_opcode {
	SET_LOW_PORT = 0x80,
	READ_LOW_PORT = 0x81,
	SET_HIGH_PORT = 0x82,
	READ_HIGH_PORT = 0x83,
	BAD_COMMAND = 0xEE
};

enum bitmode {
	RESET = 0x00,
	MPSSE = 0x200
};

enum usb_request {
	SET_BITMODE = 0x0B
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
			       SET_BITMODE,
			       USB_TYPE_VENDOR | USB_RECIP_DEVICE | USB_DIR_OUT,
			       bitmode, index, NULL, 0, USB_TIMEOUT);
}

static int ftx232_test(struct ftx232_dev *ftx232)
{
	int act_len = 0, ret;
	uint8_t buff[] = { BAD_COMMAND };

	ret = usb_bulk_msg(ftx232->udev, ftx232->write_pipe, buff, 1, &act_len,
			   USB_TIMEOUT);
	if (ret < 0)
		return ret;

	ret = usb_bulk_msg(ftx232->udev, ftx232->read_pipe, ftx232->rx_buf,
			   ftx232->rx_len, &act_len, USB_TIMEOUT);
	if (ret < 0)
		return ret;

	if (ftx232->rx_buf[2] != 0xFA || ftx232->rx_buf[3] != BAD_COMMAND) {
		dev_err(&ftx232->intf->dev, "Unexpected MPSSE response\n");
		ret = -EPROTO;
	}

	return ret;
}

static int ftx232_port_read(struct ftx232_dev *ftx232, enum mpsse_opcode opcode)
{
	uint8_t buff[] = { opcode };
	int act_len, ret;

	ret = usb_bulk_msg(ftx232->udev, ftx232->write_pipe, buff, 1, &act_len,
			   USB_TIMEOUT);
	if (ret < 0)
		return ret;

	ret = usb_bulk_msg(ftx232->udev, ftx232->read_pipe, ftx232->rx_buf,
			   ftx232->rx_len, &act_len, USB_TIMEOUT);
	if (ret < 0)
		return ret;

	if (act_len != 3) {
		dev_err(&ftx232->intf->dev,
			"Unexpected response for port read request\n");
		return -EPROTO;
	}

	if (opcode == READ_LOW_PORT)
		return (ftx232->rx_buf[2] >> 4) & 0xF;

	return ftx232->rx_buf[2];
}

static int ftx232_port_write(struct ftx232_dev *ftx232,
			     enum mpsse_opcode opcode)
{
	int act_len = 0, ret;
	uint8_t buff[] = { opcode, 0, 0 };

	if (opcode == SET_HIGH_PORT) {
		buff[1] = (ftx232->gpio_data >> 4) & 0xFF;
		buff[2] = (ftx232->gpio_direction >> 4) & 0xFF;
	} else {
		buff[1] = (ftx232->gpio_data & 0xF) << 4;
		buff[2] = (ftx232->gpio_direction & 0xF) << 4;
	}

	ret = usb_bulk_msg(ftx232->udev, ftx232->write_pipe, buff, 3, &act_len,
			   USB_TIMEOUT);
	if (ret)
		dev_err(&ftx232->intf->dev, "Error writing GPIO port\n");

	return ret;
}

static int ftx232_get_direction(struct gpio_chip *gc, unsigned int offset)
{
	struct ftx232_dev *ftx232 = gpiochip_get_data(gc);

	return (ftx232->gpio_direction & 1 << offset) == 0 ?
		       GPIO_LINE_DIRECTION_IN :
		       GPIO_LINE_DIRECTION_OUT;
}

static int ftx232_set_input(struct gpio_chip *gc, unsigned int offset)
{
	struct ftx232_dev *ftx232 = gpiochip_get_data(gc);
	int ret;

	mutex_lock(&ftx232->gpio_lock);

	ftx232->gpio_direction &= ~(1 << offset);
	ftx232->gpio_data &= ~(1 << offset);
	ret = ftx232_port_write(ftx232, SET_OPCODE(offset));

	mutex_unlock(&ftx232->gpio_lock);

	return ret;
}

static int ftx232_set_output(struct gpio_chip *gc, unsigned int offset,
			     int value)
{
	struct ftx232_dev *ftx232 = gpiochip_get_data(gc);
	int ret;

	mutex_lock(&ftx232->gpio_lock);

	ftx232->gpio_direction |= 1 << offset;

	if (value)
		ftx232->gpio_data |= BIT(offset);
	else
		ftx232->gpio_data &= ~BIT(offset);

	ret = ftx232_port_write(ftx232, SET_OPCODE(offset));

	mutex_unlock(&ftx232->gpio_lock);

	return ret;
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
		*bits |= ret;
	}

	*bits &= *mask;
	return 0;
}

static int ftx232_get(struct gpio_chip *gc, unsigned int offset)
{
	unsigned long mask = 1 << offset;
	unsigned long bits = 0;
	int ret;

	ret = ftx232_get_multiple(gc, &mask, &bits);
	if (ret < 0)
		return ret;

	return bits > 0;
}


#ifdef USE_NEW_GPIO_API
static int ftx232_set(struct gpio_chip *gc, unsigned int offset, int value)
{
	int ret;
	struct ftx232_dev *ftx232 = gpiochip_get_data(gc);

	mutex_lock(&ftx232->gpio_lock);

	if (value)
		ftx232->gpio_data |= BIT(offset);
	else
		ftx232->gpio_data &= ~BIT(offset);

	ret = ftx232_port_write(ftx232, SET_OPCODE(offset));

	mutex_unlock(&ftx232->gpio_lock);

	return ret;
}

static int ftx232_set_multiple(struct gpio_chip *gc, unsigned long *mask,
				unsigned long *bits)
{
	int ret = 0;
	struct ftx232_dev *ftx232 = gpiochip_get_data(gc);

	mutex_lock(&ftx232->gpio_lock);

	ftx232->gpio_data = (ftx232->gpio_data & ~*mask) | (*mask & *bits);

	if (*mask & 0xFF0) {
		ret = ftx232_port_write(ftx232, SET_HIGH_PORT);
		if (ret < 0) {
			mutex_unlock(&ftx232->gpio_lock);
			return ret;
		}
	}

	if (*mask & 0xF)
		ret = ftx232_port_write(ftx232, SET_LOW_PORT);

	mutex_unlock(&ftx232->gpio_lock);

	return ret;
}
#else
static void ftx232_set(struct gpio_chip *gc, unsigned int offset, int value)
{
	struct ftx232_dev *ftx232 = gpiochip_get_data(gc);

	mutex_lock(&ftx232->gpio_lock);

	if (value)
		ftx232->gpio_data |= BIT(offset);
	else
		ftx232->gpio_data &= ~BIT(offset);

	ftx232_port_write(ftx232, SET_OPCODE(offset));

	mutex_unlock(&ftx232->gpio_lock);
}

static void ftx232_set_multiple(struct gpio_chip *gc, unsigned long *mask,
				unsigned long *bits)
{
	struct ftx232_dev *ftx232 = gpiochip_get_data(gc);

	mutex_lock(&ftx232->gpio_lock);

	ftx232->gpio_data = (ftx232->gpio_data & ~*mask) | (*mask & *bits);

	if (*mask & 0xFF0)
		ftx232_port_write(ftx232, SET_HIGH_PORT);

	if (*mask & 0xF)
		ftx232_port_write(ftx232, SET_LOW_PORT);

	mutex_unlock(&ftx232->gpio_lock);
}
#endif

static int ftx232_request(struct gpio_chip *gc, unsigned int offset)
{
	struct ftx232_dev *ftx232 = gpiochip_get_data(gc);
	int ret = 0;

	mutex_lock(&ftx232->gpio_lock);
	if (!ftx232->gpio_used) {
		ftx232->gpio_direction = 0x00;
		ftx232->gpio_data = 0x00;

		ret = ftx232_port_write(ftx232, SET_HIGH_PORT);
		if (ret < 0) {
			mutex_unlock(&ftx232->gpio_lock);
			return ret;
		}

		ret = ftx232_port_write(ftx232, SET_LOW_PORT);
		if (ret < 0) {
			mutex_unlock(&ftx232->gpio_lock);
			return ret;
		}

		ftx232->gpio_used = true;
	}
	mutex_unlock(&ftx232->gpio_lock);

	return ret;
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

	ftx232->ctrl_pipe = usb_sndctrlpipe(udev, 0);
	ftx232->write_pipe = usb_sndbulkpipe(udev, usb_endpoint_num(out));
	ftx232->read_pipe = usb_rcvbulkpipe(udev, usb_endpoint_num(in));

	ret = ftx232_set_bitmode(ftx232, RESET);
	if (ret < 0) {
		dev_err(&intf->dev, "Failed to reset the device: %d\n", ret);
		goto error_device_setup_failed;
	}

	ret = ftx232_set_bitmode(ftx232, MPSSE);
	if (ret < 0) {
		dev_err(&intf->dev, "Failed to set MPSSE mode: %d\n", ret);
		goto error_device_setup_failed;
	}

	ret = ftx232_test(ftx232);
	if (ret < 0) {
		dev_err(&intf->dev, "MPSSE test failed: %d\n", ret);
		goto error_device_setup_failed;
	}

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

	usb_set_intfdata(intf, ftx232);
	return devm_gpiochip_add_data(&intf->dev, &ftx232->gpio, ftx232);

error_device_setup_failed:
	devm_kfree(&udev->dev, ftx232->rx_buf);

error_rx_buf_alloc:
	devm_kfree(&udev->dev, ftx232);

	return ret;
}

static void ftx232_disconnect(struct usb_interface *intf)
{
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
