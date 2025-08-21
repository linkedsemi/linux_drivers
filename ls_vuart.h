#ifndef LS_VUART_H
#define LS_VUART_H
#include <linux/serial_core.h>

struct ls_vuart
{
    struct uart_port port;
    void (*tx_callback)(void *);
    void *cb_data;
    bool local_enabled;
};
bool ls_vuart_local_tx_empty(struct ls_vuart *vuart);
u8 ls_vuart_get_tx_char(struct ls_vuart *vuart);
void ls_vuart_char_rx_handle(struct ls_vuart *vuart,u8 val);
int ls_vuart_port_add(struct ls_vuart *vuart,struct device *dev,int id,void (*tx_callback)(void *),void *cb_data);
void ls_vuart_port_remove(struct ls_vuart *vuart);

#endif
