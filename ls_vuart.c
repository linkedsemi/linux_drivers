#include <linux/init.h>
#include <linux/module.h>
#include <linux/printk.h>
#include <linux/of.h>
#include <linux/io.h>
#include <linux/of_platform.h>
#include <linux/serial.h>
#include <linux/serial_core.h>
#include <linux/tty.h>
#include <linux/tty_flip.h>
#include "ls_vuart.h"
#define DEVICE_NAME	"ls-vuart"
#define LS_VUART_NR_UARTS 3


static struct uart_driver ls_vuart_driver = {
	.owner		= THIS_MODULE,
	.driver_name	= DEVICE_NAME,
	.dev_name	= "ttyS",
	.major		= TTY_MAJOR,
	.minor		= 64,
	.nr		= LS_VUART_NR_UARTS,
};

bool ls_vuart_local_tx_empty(struct ls_vuart *vuart)
{
    struct uart_port *port = &vuart->port;
	struct circ_buf *xmit = &port->state->xmit;
    return !vuart->local_enabled||uart_circ_empty(xmit);
}
EXPORT_SYMBOL(ls_vuart_local_tx_empty);

u8 ls_vuart_get_tx_char(struct ls_vuart *vuart)
{
    u8 val;
    struct circ_buf *xmit = &vuart->port.state->xmit;
    val = xmit->buf[xmit->tail++];
    xmit->tail %= SERIAL_XMIT_SIZE;
    vuart->port.icount.tx++;
    return val;
}
EXPORT_SYMBOL(ls_vuart_get_tx_char);

void ls_vuart_char_rx_handle(struct ls_vuart *vuart,u8 val)
{
    struct uart_port *port = &vuart->port;
    if(vuart->local_enabled)
    {
        port->icount.rx++;
        tty_insert_flip_char(&port->state->port, val, TTY_NORMAL);
        tty_flip_buffer_push(&port->state->port);
    }
}
EXPORT_SYMBOL(ls_vuart_char_rx_handle);

static unsigned int ls_vuart_tx_empty(struct uart_port *port)
{
    return TIOCSER_TEMT;
}

static unsigned int ls_vuart_get_mctrl(struct uart_port *port)
{
	return TIOCM_CTS | TIOCM_DSR | TIOCM_CAR;
}

static void ls_vuart_set_mctrl(struct uart_port *port, unsigned int mctrl)
{

}

static void ls_vuart_stop_tx(struct uart_port *port)
{

}

static void ls_vuart_stop_rx(struct uart_port *port)
{

}

static void ls_vuart_start_tx(struct uart_port *port)
{
    struct ls_vuart *priv = container_of(port,struct ls_vuart,port);
    priv->tx_callback(priv->cb_data);
}

static void ls_vuart_set_termios(struct uart_port *port,
				 struct ktermios *termios,
				 struct ktermios *old)
{

}

static int ls_vuart_startup(struct uart_port *port)
{
    struct ls_vuart *priv = container_of(port,struct ls_vuart,port);
    priv->local_enabled = true;
    return 0;
}

static void ls_vuart_shutdown(struct uart_port *port)
{
    struct ls_vuart *priv = container_of(port,struct ls_vuart,port);
    priv->local_enabled = false;
}

static const char *ls_vuart_type(struct uart_port *port)
{
	return DEVICE_NAME;
}

static void ls_vuart_config_port(struct uart_port *port, int flags)
{

}

static const struct uart_ops ls_vuart_ops = {
	.tx_empty       = ls_vuart_tx_empty,
	.get_mctrl      = ls_vuart_get_mctrl,
	.set_mctrl      = ls_vuart_set_mctrl,
	.start_tx       = ls_vuart_start_tx,
	.stop_tx        = ls_vuart_stop_tx,
	.stop_rx        = ls_vuart_stop_rx,
	.startup        = ls_vuart_startup,
	.shutdown       = ls_vuart_shutdown,
	.set_termios    = ls_vuart_set_termios,
	.type           = ls_vuart_type,
	.config_port	= ls_vuart_config_port,
};

int ls_vuart_port_add(struct ls_vuart *vuart,struct device *dev,int id,void (*tx_callback)(void *),void *cb_data)
{
    if(id >= LS_VUART_NR_UARTS)
    {
        return -EINVAL;
    }
    vuart->port.dev = dev;
    vuart->port.line = id;
    vuart->port.iotype = UPIO_MEM;
    vuart->port.ops = &ls_vuart_ops;
    vuart->port.flags = UPF_BOOT_AUTOCONF;
    vuart->port.type = PORT_UNKNOWN;
    vuart->tx_callback = tx_callback;
    vuart->cb_data = cb_data;
    return uart_add_one_port(&ls_vuart_driver,&vuart->port);
}
EXPORT_SYMBOL(ls_vuart_port_add);

void ls_vuart_port_remove(struct ls_vuart *vuart)
{
    uart_remove_one_port(&ls_vuart_driver, &vuart->port);
}
EXPORT_SYMBOL(ls_vuart_port_remove);


static int __init ls_vuart_init(void)
{
    return uart_register_driver(&ls_vuart_driver);
}

static void __exit ls_vuart_exit(void)
{
	uart_unregister_driver(&ls_vuart_driver);
}

module_init(ls_vuart_init);
module_exit(ls_vuart_exit);

MODULE_LICENSE("GPL");