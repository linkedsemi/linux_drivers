#include <linux/init.h>
#include <linux/module.h>
#include <linux/printk.h>
#include <linux/of.h>
#include <linux/io.h>
#include <linux/platform_device.h>
#include <linux/irq.h>
#include <linux/interrupt.h>
#include <linux/mfd/syscon.h>
#include <linux/atomic.h>
#include <linux/list.h>
#include <linux/stdarg.h>
#include "ls_espi_lpc_common.h"
#define DEVICE_NAME "ls-espi"


#define ESPI_DEV_ID				0x004
#define ESPI_GEN_CFG 			0x008
#define 	ESPI_CRC_EN				BIT(31)
#define 	ESPI_RSP_MOD_EN			BIT(30)
#define 	ESPI_ALERT_MODE			BIT(28)
#define		ESPI_IO_MODE_MASK		GENMASK(27,26)
#define		ESPI_IO_MODE_SHIFT		26
#define		ESPI_IO_MODE_SUPP_MASK	GENMASK(25,24)
#define		ESPI_IO_MODE_SUPP_SHIFT	24
#define 	ESPI_OD_ALERT			BIT(23)
#define 	ESPI_OP_FREQ_MASK		GENMASK(22,20)
#define		ESPI_OP_FREQ_SHIFT		20
#define		ESPI_OD_ALERT_SUPP		BIT(19)
#define		ESPI_OP_FREQ_SUPP_MASK	GENMASK(18,16)
#define		ESPI_OP_FREQ_SUPP_SHIFT	16
#define 	ESPI_MAX_WAIT_MASK		GENMASK(15,12)
#define 	ESPI_MAX_WAIT_SHIFT		12
#define		ESPI_CH_SUPP_MASK		GENMASK(7,0)
#define		ESPI_CH_SUPP_SHIFT		0
#define ESPI_CH0_CFG			0x010
#define		ESPI_PER_MAX_RD_REQ_MASK		GENMASK(14,12)
#define		ESPI_PER_MAX_RD_REQ_SHIFT		12
#define		ESPI_PER_MAX_PLOAD_MASK			GENMASK(10,8)
#define		ESPI_PER_MAX_PLOAD_SHIFT		8
#define		ESPI_PER_MAX_PLOAD_SUPP_MASK	GENMASK(6,4)
#define		ESPI_PER_MAX_PLOAD_SUPP_SHIFT	4
#define 	ESPI_PER_BUS_MST_EN				BIT(2)
#define		ESPI_PER_CH_RDY					BIT(1)
#define		ESPI_PER_CH_EN					BIT(0)
#define ESPI_CH1_CFG			0x020
#define		ESPI_VWIR_MAX_CNT_MASK			GENMASK(21,16)
#define		ESPI_VWIR_MAX_CNT_SHIFT			16
#define		ESPI_VWIR_MAX_CNT_SUPP_MASK		GENMASK(13,8)
#define		ESPI_VWIR_MAX_CNT_SUPP_SHIFT	8
#define		ESPI_VWIR_CH_RDY				BIT(1)
#define		ESPI_VWIR_CH_EN					BIT(0)
#define ESPI_CH2_CFG			0x030
#define 	ESPI_OOB_MAX_PLOAD_MASK			GENMASK(10,8)
#define		ESPI_OOB_MAX_PLOAD_SHIFT		8
#define		ESPI_OOB_MAX_PLOAD_SUPP_MASK	GENMASK(6,4)
#define 	ESPI_OOB_MAX_PLOAD_SUPP_SHIFT	4
#define 	ESPI_OOB_CH_RDY					BIT(1)
#define		ESPI_OOB_CH_EN					BIT(0)
#define ESPI_CH3_CFG			0x040
#define 	ESPI_FLS_SHARE_SUPP_MASK		GENMASK(17,16)
#define		ESPI_FLS_SHARE_SUPP_SHIFT		16
#define		ESPI_FLS_MAX_RD_REQ_MASK		GENMASK(14,12)
#define		ESPI_FLS_MAX_RD_REQ_SHIFT		12
#define		ESPI_FLS_SHARE_MODE				BIT(11)
#define		ESPI_FLS_MAX_PLOAD_MASK			GENMASK(10,8)
#define		ESPI_FLS_MAX_PLOAD_SHIFT		8
#define		ESPI_FLS_MAX_PLOAD_SUPP_MASK	GENMASK(7,5)
#define		ESPI_FLS_MAX_PLOAD_SUPP_SHIFT	5
#define		ESPI_FLS_ERS_SIZ_MASK			GENMASK(4,2)
#define		ESPI_FLS_ERS_SIZ_SHIFT			2
#define		ESPI_FLS_CH_RDY					BIT(1)
#define		ESPI_FLS_CH_EN					BIT(0)
#define ESPI_CH3_CFG2			0x044
#define		ESPI_FLS_RPMC_SUPP_MASK			GENMASK(21,16)
#define		ESPI_FLS_RPMC_SUPP_SHIFT		16
#define		ESPI_FLS_ERS_SIZ_MST_MASK		GENMASK(15,8)
#define		ESPI_FLS_ERS_SIZ_MST_SHIFT		8
#define		ESPI_FLS_MAX_RD_REQ_SUPP_MASK	GENMASK(2,0)
#define		ESPI_FLS_MAX_RD_REQ_SUPP_SHIFT	0

#define ESPI_UP_NPST_LEN_M1		0x100
#define ESPI_UP_NPST_DAT		0x104
#define ESPI_UP_NPST_ADR		0x108
#define ESPI_DN_NPST_ADR		0x10c
#define ESPI_UP_PSTC_LEN_M1		0x110
#define ESPI_UP_PSTC_DAT		0x114
#define ESPI_UP_PSTC_ADR		0x118
#define ESPI_DN_PSTC_ADR		0x11c
#define ESPI_UP_VWIR_LEN_M1		0x120
#define ESPI_UP_VWIR_DAT		0x124
#define ESPI_UP_VWIR_ADR		0x128
#define ESPI_UP_OOBP_LEN_M1		0x130
#define ESPI_UP_OOBP_DAT		0x134
#define ESPI_UP_OOBP_ADR		0x138
#define ESPI_DN_OOBP_ADR		0x13c
#define ESPI_UP_FLASH_LEN_M1	0x140
#define ESPI_UP_FLASH_DAT		0x144
#define ESPI_UP_FLASH_ADR		0x148
#define ESPI_DN_FLASH_ADR		0X14C

#define ESPI_ICAP_CTRL			0x150
#define ESPI_STATUS_SET			0x154
#define		ESPI_ALERT_CLEAR				BIT(17)
#define		ESPI_ALERT_SET					BIT(16)
#define		ESPI_SET_FLASH_NP_AVAIL			BIT(13)
#define		ESPI_SET_FLSH_C_AVAIL			BIT(12)
#define		ESPI_SET_FLASH_NP_FREE			BIT(9)
#define		ESPI_SET_FLASH_C_FREE			BIT(8)
#define		ESPI_SET_OOB_AVAIL				BIT(7)
#define		ESPI_SET_VWIRE_AVAIL			BIT(6)
#define		ESPI_SET_PERI_NP_AVAIL			BIT(5)
#define		ESPI_SET_PERI_PC_AVAIL			BIT(4)
#define		ESPI_SET_OOB_FREE				BIT(3)
#define		ESPI_SET_VWIRE_FREE				BIT(2)
#define		ESPI_SET_PERI_NP_FREE			BIT(1)
#define		ESPI_SET_PERI_PC_FREE			BIT(0)
#define ESPI_DN_VWIR_IDX_CTRL0	0x160
#define		ESPI_DN_VWIR_IDX_P03_MASK		GENMASK(31,24)
#define		ESPI_DN_VWIR_IDX_P03_SHIFT		24
#define		ESPI_DN_VWIR_IDX_P02_MASK		GENMASK(23,16)
#define		ESPI_DN_VWIR_IDX_P02_SHIFT		16
#define		ESPI_DN_VWIR_IDX_P01_MASK		GENMASK(15,8)
#define		ESPI_DN_VWIR_IDX_P01_SHIFT		8
#define		ESPI_DN_VWIR_IDX_P00_MASK		GENMASK(7,0)
#define		ESPI_DN_VWIR_IDX_P00_SHIFT		0
#define ESPI_DN_VWIR_IDX_CTRL1	0x164
#define		ESPI_DN_VWIR_IDX_P07_MASK		GENMASK(31,24)
#define		ESPI_DN_VWIR_IDX_P07_SHIFT		24
#define		ESPI_DN_VWIR_IDX_P06_MASK		GENMASK(23,16)
#define		ESPI_DN_VWIR_IDX_P06_SHIFT		16
#define		ESPI_DN_VWIR_IDX_P05_MASK		GENMASK(15,8)
#define		ESPI_DN_VWIR_IDX_P05_SHIFT		8
#define		ESPI_DN_VWIR_IDX_P04_MASK		GENMASK(7,0)
#define		ESPI_DN_VWIR_IDX_P04_SHIFT		0
#define ESPI_DN_VWIR_VAL0		0x180
#define		ESPI_DN_VWIR_VAL_P03_MASK		GENMASK(27,24)
#define		ESPI_DN_VWIR_VAL_P03_SHIFT		24
#define		ESPI_DN_VWIR_VAL_P02_MASK		GENMASK(19,16)
#define		ESPI_DN_VWIR_VAL_P02_SHIFT		16
#define		ESPI_DN_VWIR_VAL_P01_MASK		GENMASK(11,8)
#define		ESPI_DN_VWIR_VAL_P01_SHIFT		8
#define		ESPI_DN_VWIR_VAL_P00_MASK		GENMASK(3,0)
#define		ESPI_DN_VWIR_VAL_P00_SHIFT		0
#define ESPI_DN_VWIR_VAL1		0x184
#define		ESPI_DN_VWIR_VAL_P07_MASK		GENMASK(27,24)
#define		ESPI_DN_VWIR_VAL_P07_SHIFT		24
#define		ESPI_DN_VWIR_VAL_P06_MASK		GENMASK(19,16)
#define		ESPI_DN_VWIR_VAL_P06_SHIFT		16
#define		ESPI_DN_VWIR_VAL_P05_MASK		GENMASK(11,8)
#define		ESPI_DN_VWIR_VAL_P05_SHIFT		8
#define		ESPI_DN_VWIR_VAL_P04_MASK		GENMASK(3,0)
#define		ESPI_DN_VWIR_VAL_P04_SHIFT		0
#define ESPI_DN_VWIR_SYS0		0x1a0
#define		ESPI_DN_VWIR_VAL_S03_MASK		GENMASK(27,24)
#define		ESPI_DN_VWIR_VAL_S03_SHIFT		24
#define		ESPI_DN_VWIR_VAL_S02_MASK		GENMASK(19,16)
#define		ESPI_DN_VWIR_VAL_S02_SHIFT		16
#define ESPI_DN_VWIR_SYS1		0x1a4
#define		ESPI_DN_VWIR_VAL_S07_MASK		GENMASK(27,24)
#define		ESPI_DN_VWIR_VAL_S07_SHIFT		24

#define ESPI_INT_MASK			0x200
#define ESPI_INT_CLR			0x204
#define ESPI_INT_STT			0x208
#define ESPI_INT_RAW			0x20c
#define		ESPI_INT_DN_RESET				BIT(26)
#define		ESPI_INT_DN_VWIR_P07			BIT(25)
#define		ESPI_INT_DN_VWIR_P06			BIT(24)
#define		ESPI_INT_DN_VWIR_P05			BIT(23)
#define		ESPI_INT_DN_VWIR_P04			BIT(22)
#define		ESPI_INT_DN_VWIR_P03			BIT(21)
#define		ESPI_INT_DN_VWIR_P02			BIT(20)
#define		ESPI_INT_DN_VWIR_P01			BIT(19)
#define		ESPI_INT_DN_VWIR_P00			BIT(18)
#define 	ESPI_INT_DN_VWIR_S07			BIT(17)
#define		ESPI_INT_DN_VWIR_S03			BIT(16)
#define		ESPI_INT_DN_VWIR_S02			BIT(15)
#define		ESPI_INT_DN_CFG					BIT(14)
#define		ESPI_INT_UP_FIFO_UDR			BIT(13)
#define		ESPI_INT_DN_FIFO_OVR			BIT(12)
#define		ESPI_INT_FLSN_AVAIL				BIT(11)
#define		ESPI_INT_FLSC_AVAIL				BIT(10)
#define		ESPI_INT_FLSN_FREE				BIT(9)
#define		ESPI_INT_FLSC_FREE				BIT(8)
#define		ESPI_INT_OOB_AVAIL				BIT(7)
#define		ESPI_INT_VWIR_AVAIL				BIT(6)
#define		ESPI_INT_NPST_AVAIL				BIT(5)
#define		ESPI_INT_PSTC_AVAIL				BIT(4)
#define		ESPI_INT_OOB_FREE				BIT(3)
#define		ESPI_INT_VWIR_FREE				BIT(2)
#define		ESPI_INT_NPST_FREE				BIT(1)
#define		ESPI_INT_PSTC_FREE				BIT(0)		
#define ESPI_STATUS				0x210
#define ESPI_STATUS_SENT		0x214

#define ESPI_SYS_EVT_2_SLP_S5_N	BIT(2)
#define ESPI_SYS_EVT_2_SLP_S4_N BIT(1)
#define ESPI_SYS_EVT_2_SLP_S3_N BIT(0)

#define ESPI_SYS_EVT_3_OOB_RST_WARN BIT(2)
#define ESPI_SYS_EVT_3_PLTRST_N BIT(1)
#define ESPI_SYS_EVT_3_SUS_STAT_N BIT(0)

#define ESPI_SYS_EVT_4_PME_N_VLD BIT(7)
#define ESPI_SYS_EVT_4_WAKE_N_VLD BIT(6)
#define ESPI_SYS_EVT_4_OOB_RST_ACK_VLD BIT(4)
#define ESPI_SYS_EVT_4_PME_N BIT(3)
#define ESPI_SYS_EVT_4_WAKE_N BIT(2)
#define ESPI_SYS_EVT_4_OOB_RST_ACK BIT(0)

#define ESPI_SYS_EVT_5_SLAVE_BOOT_LOAD_STATUS_VLD BIT(7)
#define ESPI_SYS_EVT_5_ERROR_NONFATAL_VLD BIT(6)
#define ESPI_SYS_EVT_5_ERROR_FATAL_VLD BIT(5)
#define ESPI_SYS_EVT_5_SLAVE_BOOT_LOAD_DONE_VLD BIT(4)
#define ESPI_SYS_EVT_5_SLAVE_BOOT_LOAD_STATUS BIT(3)
#define ESPI_SYS_EVT_5_ERROR_NONFATAL BIT(2)
#define ESPI_SYS_EVT_5_ERROR_FATAL BIT(1)
#define ESPI_SYS_EVT_5_SLAVE_BOOT_LOAD_DONE BIT(0)

#define ESPI_SYS_EVT_6_HOST_RST_ACK_VLD BIT(7)
#define ESPI_SYS_EVT_6_RCIN_N_VLD BIT(6)
#define ESPI_SYS_EVT_6_SMI_N_VLD BIT(5)
#define ESPI_SYS_EVT_6_SCI_N_VLD BIT(4)
#define ESPI_SYS_EVT_6_HOST_RST_ACK BIT(3)
#define ESPI_SYS_EVT_6_RCIN_N BIT(2)
#define ESPI_SYS_EVT_6_SMI_N BIT(1)
#define ESPI_SYS_EVT_6_SCI_N BIT(0)

#define ESPI_SYS_EVT_7_NMIOUT_N BIT(2)
#define ESPI_SYS_EVT_7_SMIOUT_N BIT(1)
#define ESPI_SYS_EVT_7_HOST_RST_WARN BIT(0)


#define ESPI_NP_RX_BUF_OFFSET	0x800
#define ESPI_PC_RX_BUF_OFFSET	0x900
#define ESPI_PC_TX_BUF_OFFSET	0xa00
#define ESPI_VW_TX_BUF_OFFSET   0xb00

static inline u8 *np_rx_buf_get(void __iomem *base)
{
	return base + ESPI_NP_RX_BUF_OFFSET;
}

static inline u8 *pc_rx_buf_get(void __iomem *base)
{
	return base + ESPI_PC_RX_BUF_OFFSET;
}

static inline u8 *pc_tx_buf_get(void __iomem *base)
{
	return base + ESPI_PC_TX_BUF_OFFSET;
}

static inline u8 *vw_tx_buf_get(void __iomem *base)
{
	return base + ESPI_VW_TX_BUF_OFFSET;
}

static void espi_vw_tx(struct ls_espi_lpc_struct *espi,u8 count,u8 idx,u8 val,...)
{
	unsigned long flags;
	va_list vargs;
	u32 espi_stat;
	u32 vw_first_word = val<<16|idx<<8|(count - 1);
	u8 *vw_tx = vw_tx_buf_get(espi->base);
	spin_lock_irqsave(&espi->u.espi.vw_tx_lock,flags);
	do{
		espi_stat = ioread32(espi->base+ESPI_STATUS);
	}while(espi_stat & ESPI_SET_VWIRE_AVAIL);
	iowrite32(count*2,espi->base+ESPI_UP_VWIR_LEN_M1);
	count--;
	va_start(vargs,val);
	if(count>0)
	{
		idx = va_arg(vargs,unsigned);
		val = va_arg(vargs,unsigned);
		vw_first_word |= idx<<24;
		*vw_tx++ = val;
		count--;
	}
	while(count--)
	{
		idx = va_arg(vargs,unsigned);
		val = va_arg(vargs,unsigned);
		*vw_tx++ = idx;
		*vw_tx++ = val;
	}
	va_end(vargs);
	iowrite32(vw_first_word,espi->base+ESPI_UP_VWIR_DAT);
	iowrite32(ESPI_ALERT_SET|ESPI_SET_VWIRE_AVAIL,espi->base+ESPI_STATUS_SET);
	spin_unlock_irqrestore(&espi->u.espi.vw_tx_lock,flags);
}

static void espi_send_boot_done(struct ls_espi_lpc_struct *espi)
{
	espi_vw_tx(espi,1,5,ESPI_SYS_EVT_5_SLAVE_BOOT_LOAD_DONE_VLD|ESPI_SYS_EVT_5_SLAVE_BOOT_LOAD_DONE|
						ESPI_SYS_EVT_5_SLAVE_BOOT_LOAD_STATUS_VLD|ESPI_SYS_EVT_5_SLAVE_BOOT_LOAD_STATUS);
}

static void espi_send_oob_rst_ack(struct ls_espi_lpc_struct *espi)
{
	espi_vw_tx(espi,1,4,ESPI_SYS_EVT_4_OOB_RST_ACK_VLD|ESPI_SYS_EVT_4_OOB_RST_ACK);
}

static void espi_send_host_rst_ack(struct ls_espi_lpc_struct *espi)
{
	espi_vw_tx(espi,1,6,ESPI_SYS_EVT_6_HOST_RST_ACK_VLD|ESPI_SYS_EVT_6_HOST_RST_ACK);
}

static void espi_send_edge_int_evt(struct ls_espi_lpc_struct *espi,u8 idx)
{
	espi_vw_tx(espi,2,idx&0x80?1:0,1<<7|(idx&0x7f),idx&0x80?1:0,idx&0x7f);
}

static void espi_send_level_int_evt(struct ls_espi_lpc_struct *espi,u8 idx,u8 active)
{
	espi_vw_tx(espi,1,idx&0x80?1:0,active<<7|(idx&0x7f));
}

static void mem_io_rd_rsp_pkt_build(u8 len,u32 data,u8 *up_data_buf,u32 *up_first_word,u16 *up_len)
{
	*up_first_word = 0x0f| len<<16|(data & 0xff)<<24;
	*up_len = 3+len;
	up_data_buf[0] = data>>8;
	up_data_buf[1] = data>>16;
	up_data_buf[2] = data>>24;
}

static irqreturn_t ls_espi_irq(int irq, void *arg)
{
	struct ls_espi_lpc_struct *espi = arg;
	unsigned int_stt = ioread32(espi->base+ESPI_INT_STT);
	if(int_stt & ESPI_INT_NPST_FREE)
	{
		u8 *rx = np_rx_buf_get(espi->base);
		u8 opcode = rx[0];
		iowrite32(ESPI_INT_NPST_FREE,espi->base+ESPI_INT_CLR);
		if((opcode&~0xf)==0x40)
		{
			u32 up_first_word = 0;
			u16 up_len = 1;
			u8 len = (opcode&0x3) + 1;
			u8 *up_data_remain = pc_tx_buf_get(espi->base); 
			u32 res;
			if(opcode&0x8)	//PUT_MEMRD32_SHORT
			{
				u32 addr = rx[1]<<24|rx[2]<<16|rx[3]<<8|rx[4];
				BUG_ON(opcode&0x4);
				memrd_short(espi,len,addr,&res);
				mem_io_rd_rsp_pkt_build(len,res,up_data_remain,&up_first_word,&up_len);
			}else
			{
				u16 addr = rx[1]<<8 | rx[2];
				if(opcode&0x4) //PUT_IOWR_SHORT
				{
					iowr_short(espi,len,addr,&rx[3]);
					up_first_word = 6;
					up_len = 3;
				}else	//PUT_IORD_SHORT
				{
					iord_short(espi,len,addr,&res);
					mem_io_rd_rsp_pkt_build(len,res,up_data_remain,&up_first_word,&up_len);
				}
			}
			iowrite32(up_first_word,espi->base+ESPI_UP_PSTC_DAT);
			iowrite32(up_len-1,espi->base+ESPI_UP_PSTC_LEN_M1);
		}
		iowrite32(ESPI_ALERT_SET|ESPI_SET_PERI_PC_AVAIL|ESPI_SET_PERI_NP_FREE,espi->base+ESPI_STATUS_SET);
	}
	if(int_stt & ESPI_INT_PSTC_FREE)
	{
		u8 *rx = pc_rx_buf_get(espi->base);
		u8 opcode = rx[0];
		iowrite32(ESPI_INT_PSTC_FREE,espi->base+ESPI_INT_CLR);
		if((opcode&~0x3)==0x4c) //PUT_MEMWR32_SHORT
		{
			u8 len = (opcode & 0x3) + 1;
			u32 addr = rx[1]<<24|rx[2]<<16|rx[3]<<8|rx[4];
			memwr_short(espi,len,addr,&rx[5]);
		}

		iowrite32(ESPI_SET_PERI_PC_FREE,espi->base+ESPI_STATUS_SET);
	}
	if(int_stt & ESPI_INT_DN_VWIR_S02)
	{
		u32 dn_vwir_sys0 = ioread32(espi->base+ESPI_DN_VWIR_SYS0);
		u8 s02 = dn_vwir_sys0>>16&0xf;
		espi->u.espi.slp_s3_n = s02&ESPI_SYS_EVT_2_SLP_S3_N ? 1:0;
		espi->u.espi.slp_s4_n = s02&ESPI_SYS_EVT_2_SLP_S4_N ? 1:0;
		espi->u.espi.slp_s5_n = s02&ESPI_SYS_EVT_2_SLP_S5_N ? 1:0;
		iowrite32(ESPI_INT_DN_VWIR_S02,espi->base+ESPI_INT_CLR);
	}
	if(int_stt & ESPI_INT_DN_VWIR_S03)
	{
		u32 dn_vwir_sys0 = ioread32(espi->base+ESPI_DN_VWIR_SYS0);
		u8 s03 = dn_vwir_sys0>>24&0xf;
		if(s03&ESPI_SYS_EVT_3_OOB_RST_WARN)
		{
			espi_send_oob_rst_ack(espi);
		}
		espi->u.espi.pltrst_n = s03&ESPI_SYS_EVT_3_PLTRST_N ? 1:0;
		espi->u.espi.sus_stat_n = s03&ESPI_SYS_EVT_3_SUS_STAT_N ? 1:0;
		iowrite32(ESPI_INT_DN_VWIR_S03,espi->base+ESPI_INT_CLR);
	}
	if(int_stt & ESPI_INT_DN_VWIR_S07)
	{
		u32 dn_vwir_sys1 = ioread32(espi->base+ESPI_DN_VWIR_SYS1);
		u8 s07 = dn_vwir_sys1>>24&0xf;
		if(s07&ESPI_SYS_EVT_7_HOST_RST_WARN)
		{
			espi_send_host_rst_ack(espi);
		}
		espi->u.espi.nmiout_n = s07&ESPI_SYS_EVT_7_NMIOUT_N? 1:0;
		espi->u.espi.smiout_n = s07&ESPI_SYS_EVT_7_SMIOUT_N? 1:0;
		iowrite32(ESPI_INT_DN_VWIR_S07,espi->base+ESPI_INT_CLR);
	}
	if(int_stt & ESPI_INT_DN_RESET)
	{
		while(1);
	}
	return IRQ_HANDLED;

}

static void espi_reg_init(void __iomem *base)
{
	iowrite32(0x0<<ESPI_IO_MODE_SUPP_SHIFT|0<<ESPI_OP_FREQ_SUPP_SHIFT|0xf<<ESPI_CH_SUPP_SHIFT,base+ESPI_GEN_CFG);
	iowrite32(0x1<<ESPI_PER_MAX_PLOAD_SUPP_SHIFT|ESPI_PER_CH_RDY,base+ESPI_CH0_CFG);
	iowrite32(0x1f<<ESPI_VWIR_MAX_CNT_SUPP_SHIFT|ESPI_VWIR_CH_RDY,base+ESPI_CH1_CFG);
	iowrite32(0x1<<ESPI_OOB_MAX_PLOAD_SUPP_SHIFT|ESPI_OOB_CH_RDY,base+ESPI_CH2_CFG);
	iowrite32(0x3<<ESPI_FLS_SHARE_SUPP_SHIFT|0x1<<ESPI_FLS_MAX_PLOAD_SUPP_SHIFT|ESPI_FLS_CH_RDY,base+ESPI_CH3_CFG);

	iowrite32(ESPI_ALERT_CLEAR|ESPI_SET_VWIRE_FREE|ESPI_SET_OOB_FREE
		|ESPI_SET_PERI_NP_FREE|ESPI_SET_PERI_PC_FREE
		|ESPI_SET_FLASH_C_FREE|ESPI_SET_FLASH_NP_FREE,base+ESPI_STATUS_SET);
	iowrite32(ESPI_NP_RX_BUF_OFFSET,base+ESPI_DN_NPST_ADR);
	iowrite32(ESPI_PC_RX_BUF_OFFSET,base+ESPI_DN_PSTC_ADR);
	iowrite32(ESPI_PC_TX_BUF_OFFSET,base+ESPI_UP_PSTC_ADR);
	iowrite32(ESPI_VW_TX_BUF_OFFSET,base+ESPI_UP_VWIR_ADR);
	iowrite32(ESPI_INT_DN_RESET|ESPI_INT_PSTC_FREE|ESPI_INT_NPST_FREE|ESPI_INT_DN_VWIR_S02|ESPI_INT_DN_VWIR_S03|ESPI_INT_DN_VWIR_S07,base+ESPI_INT_CLR);
	iowrite32(ESPI_INT_DN_RESET|ESPI_INT_PSTC_FREE|ESPI_INT_NPST_FREE|ESPI_INT_DN_VWIR_S02|ESPI_INT_DN_VWIR_S03|ESPI_INT_DN_VWIR_S07,base+ESPI_INT_MASK);
}

static int ls_espi_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
    struct ls_espi_lpc_struct *priv = devm_kzalloc(dev, sizeof(*priv), GFP_KERNEL);
    struct resource *res;
	int irq,rc;
	if (!priv)
		return -ENOMEM;
	
	priv->u.espi.slp_s3_n = 1;
	priv->u.espi.slp_s4_n = 1;
	priv->u.espi.slp_s5_n = 1;
	priv->u.espi.pltrst_n = 1;
	priv->u.espi.sus_stat_n = 1;
	priv->u.espi.nmiout_n = 1;
	priv->u.espi.smiout_n = 1;
	priv->raise_edge_irq = espi_send_edge_int_evt;
	priv->set_level_irq = espi_send_level_int_evt;
	
	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	if (!res) {
		dev_err(dev, "cannot get resource\n");
		return -ENODEV;
	}
    priv->base = devm_ioremap_resource(dev, res);
	if (IS_ERR(priv->base)) {
		dev_err(dev, "cannot map registers\n");
		return PTR_ERR(priv->base);
	}
	irq = platform_get_irq(pdev, 0);
    if(irq<0) {
		dev_err(dev, "cannot get irq\n");
        return irq;
    }
    rc = devm_request_irq(dev, irq, ls_espi_irq, IRQF_SHARED,
				dev_name(dev), priv);
    if(rc<0) {
		dev_err(dev, "cannot request irq\n");
        return rc;
    }

	INIT_LIST_HEAD(&priv->peri_io_list);
	INIT_LIST_HEAD(&priv->peri_mem_list);

	spin_lock_init(&priv->u.espi.vw_tx_lock);
	platform_set_drvdata(pdev, priv);

    espi_reg_init(priv->base);
	espi_send_boot_done(priv);

    return 0;
}

static int ls_espi_remove(struct platform_device *pdev)
{

    return 0;
}

static const struct of_device_id ls_espi_match[] = {
	{ .compatible = "linkedsemi,ls-espi" },
	{ }
};
MODULE_DEVICE_TABLE(of, ls_espi_match);

static struct platform_driver ls_espi_driver = {
	.driver = {
		.name		= DEVICE_NAME,
		.of_match_table	= ls_espi_match,
	},
	.probe	= ls_espi_probe,
	.remove	= ls_espi_remove,
};
module_platform_driver(ls_espi_driver);

MODULE_LICENSE("GPL");

