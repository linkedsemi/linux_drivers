#include <linux/module.h> 
#include <linux/init.h> 
#include "ls_espi_lpc_common.h"

void espi_lpc_add_ioport(struct ls_espi_lpc_struct *peri,struct ls_peri_ioport *ioport,
        void (*io_read)(struct ls_peri_ioport *,u8,void *),
        void (*io_write)(struct ls_peri_ioport *,u8,u8 *),u16 addr,void *ctx)
{
    ioport->io_read = io_read;
    ioport->io_write = io_write;
    ioport->addr = addr;
	ioport->ctx = ctx;
	list_add(&ioport->head,&peri->peri_io_list);
}
EXPORT_SYMBOL(espi_lpc_add_ioport);

void espi_lpc_remove_ioport(struct ls_peri_ioport *ioport)
{
    list_del(&ioport->head);
}
EXPORT_SYMBOL(espi_lpc_remove_ioport);

void espi_lpc_add_mem(struct ls_espi_lpc_struct *peri,struct ls_peri_mem *mem,
	bool (*mem_read)(struct ls_peri_mem *,u32,u8,void *),bool (*mem_write)(struct ls_peri_mem *,u32,u8,u8 *),
	void *ctx)
{
	mem->mem_read = mem_read;
	mem->mem_write = mem_write;
	mem->ctx = ctx;
	list_add(&mem->head,&peri->peri_mem_list);
}
EXPORT_SYMBOL(espi_lpc_add_mem);

void espi_lpc_remove_mem(struct ls_peri_mem *mem)
{
	list_del(&mem->head);
}
EXPORT_SYMBOL(espi_lpc_remove_mem);

void espi_lpc_raise_edge_irq(struct ls_espi_lpc_struct *espi,u8 idx)
{
	espi->raise_edge_irq(espi,idx);
}
EXPORT_SYMBOL(espi_lpc_raise_edge_irq);

void espi_lpc_set_level_irq(struct ls_espi_lpc_struct *espi,u8 idx,u8 active)
{
	espi->set_level_irq(espi,idx,active);
}
EXPORT_SYMBOL(espi_lpc_set_level_irq);

bool iord_short(struct ls_espi_lpc_struct *espi,u8 size,u16 addr,void *res)
{
	struct list_head *ptr;
	list_for_each(ptr,&espi->peri_io_list){
		struct ls_peri_ioport *io = list_entry(ptr,struct ls_peri_ioport,head);
		if(addr == io->addr)
		{
			io->io_read(io,size,res);
			return true;
		}
	}
	return false;
}
EXPORT_SYMBOL(iord_short);

bool iowr_short(struct ls_espi_lpc_struct *espi,u8 size,u16 addr,u8 *data)
{
	struct list_head *ptr;
	list_for_each(ptr,&espi->peri_io_list){
		struct ls_peri_ioport *io = list_entry(ptr,struct ls_peri_ioport,head);
		if(addr == io->addr)
		{
			io->io_write(io,size,data);
			return true;
		}
	}
	return false;
}
EXPORT_SYMBOL(iowr_short);

bool memwr_short(struct ls_espi_lpc_struct *espi,u8 size,u32 addr,u8 *data)
{
	struct list_head *ptr;
	list_for_each(ptr,&espi->peri_mem_list){
		struct ls_peri_mem *mem = list_entry(ptr,struct ls_peri_mem,head);
		if(mem->mem_write(mem,addr,size,data))
		{
			return true;
		}
	}
	return false;
}
EXPORT_SYMBOL(memwr_short);

bool memrd_short(struct ls_espi_lpc_struct *espi,u8 size,u32 addr,void *res)
{
	struct list_head *ptr;
	list_for_each(ptr,&espi->peri_mem_list){
		struct ls_peri_mem *mem = list_entry(ptr,struct ls_peri_mem,head);
		if(mem->mem_read(mem,addr,size,res))
		{
			return true;
		}
	}
	return false;
}
EXPORT_SYMBOL(memrd_short);

MODULE_LICENSE("GPL");