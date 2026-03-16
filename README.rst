==================
FTx232 GPIO Driver
==================

Overview
========

This is a GPIO driver for FTDI FTx232 chips family (I'm lying, only FT2232H is
supported for the time being, I'm gonna take care of FT232 and FT4232 in the
future).

This driver is different from similar others because it's a **true** GPIO Kernel
driver. That means once the driver is loaded, the operating system sees GPIO
inputs/outputs of the FTDI chip as normal GPIO lines which you can control like
they are native to the system. For example, you can use the popular ``gpioset``
or ``gpioget`` tools to write and read the lines, or you can do that from any
other program that uses ``libgpiod`` (like Python's **gpiod** package).

Rationale
=========

The reason I created this driver was to escape from Raspberry Pi hell. Don't get
me wrong, I still think RPi is invaluable tinkering tool, but its performance
isn't proportional to its price, so for more demanding use-cases, like home
server with NAS and home automation software, it's better to buy a mini PC like
Intel NUC or something similar (I bought used HP T630, works really well). The
only limitation of those devices is lack of GPIO ports which are sometimes
convenient to have. The obvious solution was a USB-GPIO adapter, but I couldn't
find a proper driver that would make the adapter appear as a native GPIO chip.

Details
=======

The driver uses FTDI MPSSE (Multi-Protocol Synchronous Serial Engine) to control
the GPIO lines. This is in contrast to the built-in **ftdi_sio** driver which
lets you control GPIO lines too, but only on certain chips, and only up to four
per each channel.

This driver gives you a full control over GPIO ports. For example, FT2232H has
two channels with **12** GPIO lines each, resulting in **24** controllable I/O
ports.

Limitations
-----------

Because GPIOs coming from the external USB device aren't truly native to the
system, it's impossible to setup interrupts on those lines (or at least I didn't
figure out how to do it yet). Instead, you have to poll the lines every certain
period.

Installation
============

Obviously, you have to clone this repo and build the driver by yourself. For
that, you need Kernel headers and build tools. Which and how to install them
depends on your platform and distro. For Debian-like distros, you can get all
necessary stuff with::

   $ sudo apt update
   $ sudo apt install linux-headers-amd64 build-essential

Then, follow the usual path::

   $ make all
   $ sudo make install

During the install phase, the built-in **ftdi_sio** driver is blacklisted in
``/etc/modprobe.d/ftdi_sio-blacklist.conf`` to avoid conflicts with this driver.

Uninstallation
--------------

To remove the driver, and get back the default capabilities offered by
**ftdi_sio**, just run::

   $ sudo make uninstall

This removes the driver completely, and also removes the blacklist file, so the
original **ftdi_sio** can be used again.

Usage
=====

After you install the driver, just plug the board into your PC, and that should
be it. To control GPIOs, you have to install **gpiod** which comes with
**libgpiod** and a few convenient command-line tools. ::

   $ sudo apt install gpiod

Now, when you run **gpiodetect**, you should see new GPIO chips like below (the
serial number in brackets may be different)::

   $ gpiodetect
   gpiochip0 [FT4YW9N1] (12 lines)
   gpiochip1 [FT4YW9N1] (12 lines)

FT2232H has two separate channels, one per each USB interface. They are
represented as two independent GPIO chips. Frist chip includes pins labeled as
``ADBUS[4:7]`` and ``ACBUS[0:7]``, and second chip: ``BDBUS[4:7]`` and
``BCBUS[0:7]``

For example, to set ``ACBUS0`` to logical 1::

   $ gpioset -c0 4=1

To get the state of ``BDBUS[1]``::

   $ gpioget -c1 1

Credits and knowledge
=====================

Some parts of the code were borrowed from `ftdi_sio.c <https://elixir.bootlin.com/linux/v6.12.77/source/drivers/usb/serial/ftdi_sio.c>`_
which was very helpful to get the general concept.

To understand how MPSSE works, the `official document <https://www.ftdichip.com/Documents/AppNotes/AN_135_MPSSE_Basics.pdf>`_
was invaluable. However, they could describe that better.

MPSSE opcodes come from another `application note <https://www.ftdichip.com/Documents/AppNotes/AN_108_Command_Processor_for_MPSSE_and_MCU_Host_Bus_Emulation_Modes.pdf>`_.

And of course, `libftdi <http://developer.intra2net.com/git/?p=libftdi;a=summary>`_
was a real MVP. Some details aren't described in datasheets at all. It would be
very hard to figure it out without looking at the code.