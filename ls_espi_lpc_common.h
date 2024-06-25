#ifndef LS_ESPI_LPC_COMMON_H
#define LS_ESPI_LPC_COMMON_H
#include <linux/list.h>
#include <linux/io.h>
#include <linux/atomic.h>
struct ls_peri_ioport
{
    struct list_head head;
    void (*io_read)(struct ls_peri_ioport *ioport,u8 size,void *res);
    void (*io_write)(struct ls_peri_ioport *ioport,u8 size,u8 *data);
    void *ctx;
    u16 addr;
};

struct ls_peri_mem
{
    struct list_head head;
    bool (*mem_read)(struct ls_peri_mem *mem,u32 addr,u8 size,void *res);
    bool (*mem_write)(struct ls_peri_mem *mem,u32 addr,u8 size,u8 *data);
    void *ctx;
};

struct ls_upstream_irq
{
    u32 id;
    u32 type;
};

struct ls_host_reg
{
    u32 base;
    u32 range;
};

struct ls_espi_lpc_struct
{
    void __iomem *base;
    struct list_head peri_io_list;
    struct list_head peri_mem_list;
    void (*raise_edge_irq)(struct ls_espi_lpc_struct *,u8);
    void (*set_level_irq)(struct ls_espi_lpc_struct *,u8,u8);
    union{
        struct {
            spinlock_t vw_tx_lock;
            u8 slp_s3_n:1,
                slp_s4_n:1,
                slp_s5_n:1,
                pltrst_n:1,
                sus_stat_n:1,
                nmiout_n:1,
                smiout_n:1;
        }espi;
        struct {
            spinlock_t serirq_src_lock;
            spinlock_t int_msk_lock;
            u32 serirq_edge_mask;
        }lpc;
    }u;
};

bool iord_short(struct ls_espi_lpc_struct *espi,u8 size,u16 addr,void *res);
bool iowr_short(struct ls_espi_lpc_struct *espi,u8 size,u16 addr,u8 *data);
bool memwr_short(struct ls_espi_lpc_struct *espi,u8 size,u32 addr,u8 *data);
bool memrd_short(struct ls_espi_lpc_struct *espi,u8 size,u32 addr,void *res);
void espi_lpc_raise_edge_irq(struct ls_espi_lpc_struct *espi,u8 idx);
void espi_lpc_set_level_irq(struct ls_espi_lpc_struct *espi,u8 idx,u8 active);
void espi_lpc_add_ioport(struct ls_espi_lpc_struct *peri,struct ls_peri_ioport *ioport,
        void (*io_read)(struct ls_peri_ioport *,u8,void *),
        void (*io_write)(struct ls_peri_ioport *,u8,u8 *),u16 addr,void *ctx);
void espi_lpc_remove_ioport(struct ls_peri_ioport *ioport);
void espi_lpc_add_mem(struct ls_espi_lpc_struct *peri,struct ls_peri_mem *mem,
	bool (*mem_read)(struct ls_peri_mem *,u32,u8,void *),bool (*mem_write)(struct ls_peri_mem *,u32,u8,u8 *),
	void *ctx);
void espi_lpc_remove_mem(struct ls_peri_mem *mem);

#endif