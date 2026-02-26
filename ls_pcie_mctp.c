#include <linux/clk.h>
#include <linux/compiler.h>
#include <linux/ptr_ring.h>
#include <linux/err.h>
#include <linux/miscdevice.h>
#include <linux/interrupt.h>
#include <linux/mfd/syscon.h>
#include <linux/of.h>
#include <linux/of_pci.h>
#include <linux/of_platform.h>
#include <linux/phy/phy.h>
#include <linux/pci.h>
#include <linux/pci_regs.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/resource.h>
#include <linux/types.h>
#include <linux/poll.h>
#include <uapi/linux/poll.h>
#include "pcie-ls.h"
#include "aspeed-mctp.h"
#define MCTP_RX_FIFO_CTRL_OFFSET 0x0
#define MCTP_RX_FIFO_POP_BIT BIT(6)
#define MCTP_RX_FIFO_WCLR_BIT BIT(7)
#define MCTP_RX_FIFO_RCLR_BIT BIT(8)
#define MCTP_RX_FIFO_WARN_LEVEL_OFFSET 0x3c
#define MCTP_RX_ATU_MATCH_MASK_OFFSET 0x40
#define MCTP_RX_FIFO_DATA0_OFFSET 0x44
#define MCTP_RX_DATA0_LENGTH_MASK GENMASK(9,0)
#define MCTP_RX_FIFO_DATA1_OFFSET 0x48
#define MCTP_RX_FIFO_INT_OFFSET 0x4c
#define MCTP_RX_FIFO_FULL_INT_MASK BIT(12)
#define MCTP_RX_FIFO_EMPTY_INT_MASK BIT(13)
#define MCTP_RX_FIFO_WARN_LEVEL_INT_MASK BIT(14)
#define MCTP_RX_FIFO_LEVEL_MASK GENMASK(5,0)
#define RX_CBUF_INCR CBUF_INCR_512

#define PCIE_VDM_HDR_SIZE 16
#define LS_PCIE_MCTP_MTU 256
#define PCIE_VDM_DATA_SIZE_DW (LS_PCIE_MCTP_MTU / 4)
#define PCIE_VDM_HDR_SIZE_DW (PCIE_VDM_HDR_SIZE / 4)
#define PCIE_MCTP_MIN_PACKET_SIZE (PCIE_VDM_HDR_SIZE + 4)

struct mctp_pcie_payload {
	u32 payload[PCIE_VDM_DATA_SIZE_DW];
};

struct mctp_pcie_tx_packet {
    struct list_head head;
	struct mctp_pcie_payload *payload;
    dma_addr_t payload_dma_addr;
    u32 hdr[PCIE_VDM_HDR_SIZE_DW];
    u32 size;
};

struct mctp_pcie_rx_packet {
    struct list_head head;
    u32 hdr[PCIE_VDM_HDR_SIZE_DW];
    u32 payload[PCIE_VDM_DATA_SIZE_DW];
};

struct ls_pcie_mctp_client {
    struct list_head head;
    struct list_head rx_q;
    struct ls_pcie_mctp *priv;
  	wait_queue_head_t wait_queue;
    struct aspeed_mctp_type_handler_ioctl type;
    bool type_valid;
};

struct ls_pcie_mctp {
    struct device *dev;
    struct ls_pcie *pcie;
    struct dma_chan *dma_write_chan;
    struct task_struct *tx_thread;
    void *rx_circular_buffer;
    phys_addr_t rx_dma_handle;
	struct ls_pcie_mctp_client *default_client;
	wait_queue_head_t tx_thread_wait_queue;
	struct miscdevice mctp_miscdev;
    struct completion tx_completion;
	struct list_head clients;
    struct list_head tx_q;
    struct list_head rx_packet_free_list;
	spinlock_t clients_lock;
    u32 tx_reg_offset;
    u32 rx_buffer_size;
    u32 rx_reg_offset;
    u16 rx_ring_count;
    u16 rx_idx;
};

static int ls_pcie_mctp_open(struct inode *inode, struct file *file)
{
	struct miscdevice *misc = file->private_data;
	struct platform_device *pdev = to_platform_device(misc->parent);
	struct ls_pcie_mctp *priv = platform_get_drvdata(pdev);
    struct ls_pcie_mctp_client *client = kzalloc(sizeof(*client), GFP_KERNEL);
    unsigned long flags;
    if (!client) {
        dev_err(priv->dev, "Failed to allocate memory for client\n");
        return -ENOMEM;
    }
    client->priv = priv;
    INIT_LIST_HEAD(&client->head);
    INIT_LIST_HEAD(&client->rx_q);

   	spin_lock_irqsave(&priv->clients_lock, flags);
    list_add_tail(&client->head, &priv->clients);
	spin_unlock_irqrestore(&priv->clients_lock, flags);

    file->private_data = client;
	return 0;
}

static int ls_pcie_mctp_release(struct inode *inode, struct file *file)
{
	struct ls_pcie_mctp_client *client = file->private_data;
    struct ls_pcie_mctp *priv = client->priv;
    unsigned long flags;
    spin_lock_irqsave(&priv->clients_lock, flags);
    list_del(&client->head);
    spin_unlock_irqrestore(&priv->clients_lock, flags);

	kfree(client);
	return 0;
}

static ssize_t ls_pcie_mctp_read(struct file *file, char __user *buf,
				size_t count, loff_t *ppos)
{
	struct ls_pcie_mctp_client *client = file->private_data;
	struct ls_pcie_mctp *priv = client->priv;
    unsigned long flags;
	if (count < PCIE_MCTP_MIN_PACKET_SIZE)
		return -EINVAL;

	if (count > sizeof(u32)*(PCIE_VDM_HDR_SIZE_DW + PCIE_VDM_DATA_SIZE_DW))
		count = sizeof(u32)*(PCIE_VDM_HDR_SIZE_DW + PCIE_VDM_DATA_SIZE_DW);

    struct mctp_pcie_rx_packet *rx_pkt = list_first_entry(&client->rx_q, struct mctp_pcie_rx_packet, head);
    if(!rx_pkt)
    {
        return -EAGAIN;
    }
    if (copy_to_user(buf, rx_pkt->hdr, count)){
        dev_err(priv->dev, "Failed to copy data to user\n");
        return -EFAULT;
    }
    spin_lock_irqsave(&priv->clients_lock,flags);
    list_move_tail(&rx_pkt->head, &priv->rx_packet_free_list);
    spin_unlock_irqrestore(&priv->clients_lock, flags);
    return count;
}

static ssize_t ls_pcie_mctp_write(struct file *file, const char __user *buf,
				 size_t count, loff_t *ppos)
{   
    struct ls_pcie_mctp_client *client = file->private_data;
    struct ls_pcie_mctp *priv = client->priv;
    struct ls_pcie *pcie = priv->pcie;
    struct device *pcie_dev = pcie->pci.dev;
	struct mctp_pcie_tx_packet *tx_packet;
	unsigned long flags;
    int ret;
	if (count < PCIE_MCTP_MIN_PACKET_SIZE)
		return -EINVAL;

	if (count > sizeof(*tx_packet->payload)+sizeof(tx_packet->hdr))
		return -ENOSPC;
    tx_packet = kzalloc(sizeof(*tx_packet), GFP_KERNEL);
    if (!tx_packet) {
        dev_err(priv->dev, "Failed to allocate memory for TX packet\n");
        return -ENOMEM;
    }
    tx_packet->payload = dma_alloc_coherent(pcie_dev, sizeof(*tx_packet->payload), &tx_packet->payload_dma_addr, GFP_KERNEL);
    if (!tx_packet->payload) {
        dev_err(priv->dev, "Failed to allocate DMA memory for TX packet payload\n");
        ret = -ENOMEM;
        goto free_tx_packet;
    }
    tx_packet->size = count;
    //TODO update packet header if needed

    if (copy_from_user(&tx_packet->hdr, buf, PCIE_VDM_HDR_SIZE)) {
        ret = -EFAULT;
        goto free_dma_buffer;
    }
    if (copy_from_user(tx_packet->payload->payload, buf + PCIE_VDM_HDR_SIZE, count - PCIE_VDM_HDR_SIZE)) {
        ret = -EFAULT;
        goto free_dma_buffer;
    }
	spin_lock_irqsave(&priv->clients_lock, flags);
	list_add_tail(&tx_packet->head, &priv->tx_q);
	spin_unlock_irqrestore(&priv->clients_lock, flags);
    wake_up_interruptible(&priv->tx_thread_wait_queue);
    return count;


free_dma_buffer:        
    dma_free_coherent(pcie_dev, sizeof(*tx_packet->payload), tx_packet->payload, tx_packet->payload_dma_addr);
free_tx_packet:
    kfree(tx_packet);
    return ret;
}


static long ls_pcie_mctp_ioctl(struct file *file,unsigned int cmd,unsigned long arg)
{

    return 0;
}

static __poll_t ls_pcie_mctp_poll(struct file *file,struct poll_table_struct *pt)
{
    struct ls_pcie_mctp_client *client = file->private_data;
    __poll_t ret = 0;
    poll_wait(file,&client->wait_queue,pt);
    if(!list_empty(&client->rx_q))
    {
        ret |= POLLIN;
    }
    return ret | POLLOUT;
}

static void ls_pcie_mctp_remove(struct platform_device *pdev)
{
    struct ls_pcie_mctp *priv = platform_get_drvdata(pdev);
    struct ls_pcie *pcie = priv->pcie;
    regmap_write(pcie->pipesys_cfg, priv->rx_reg_offset + MCTP_RX_FIFO_INT_OFFSET, 0);
    kthread_stop(priv->tx_thread);
    misc_deregister(&priv->mctp_miscdev);
    ls_pcie_dma_release_chan(priv->dma_write_chan);
    ls_pcie_clear_msgd_outbound_atu(priv->pcie);
    ls_pcie_clear_msgd_inbound_atu(priv->pcie);
    dma_unmap_single(pcie->pci.dev, priv->rx_dma_handle, priv->rx_buffer_size, DMA_FROM_DEVICE);
}

static const struct file_operations ls_pcie_mctp_fops = {
	.owner = THIS_MODULE,
	.open = ls_pcie_mctp_open,
	.release = ls_pcie_mctp_release,
	.read = ls_pcie_mctp_read,
	.write = ls_pcie_mctp_write,
	.unlocked_ioctl = ls_pcie_mctp_ioctl,
	.poll = ls_pcie_mctp_poll,
};

static struct ls_pcie_mctp_client *find_rx_client(struct ls_pcie_mctp *priv, struct mctp_pcie_rx_packet *rx_pkt)
{
    struct ls_pcie_mctp_client *client;
    list_for_each_entry(client, &priv->clients, head) {
        if(client->type_valid)
        {

        }
    }
    return priv->default_client;
}

static irqreturn_t ls_pcie_mctp_irq(int irq, void *arg)
{
    struct ls_pcie_mctp *priv = arg;
    struct ls_pcie *pcie = priv->pcie;
    u32 int_stat;
    unsigned long flags;
    irqreturn_t ret = IRQ_NONE;
    while(1)
    {
        int err = regmap_read(pcie->pipesys_cfg,priv->rx_reg_offset+MCTP_RX_FIFO_INT_OFFSET,&int_stat);
        BUG_ON(err);
        if(int_stat == 0)
        {
            break;
        }
        ret = IRQ_HANDLED;
        if(int_stat & MCTP_RX_FIFO_WARN_LEVEL_INT_MASK){
            u8 fifo_lvl = int_stat & MCTP_RX_FIFO_LEVEL_MASK;
            while(fifo_lvl--)
            {
                u16 length;
                struct mctp_pcie_rx_packet *rx_pkt = list_first_entry(&priv->rx_packet_free_list, struct mctp_pcie_rx_packet, head);
                BUG_ON(!rx_pkt);
                err = regmap_read(pcie->pipesys_cfg, priv->rx_reg_offset + MCTP_RX_FIFO_DATA0_OFFSET, &rx_pkt->hdr[0]);
                length = 4*(rx_pkt->hdr[0] & MCTP_RX_DATA0_LENGTH_MASK) + 8;
                BUG_ON(err);
                err = regmap_read(pcie->pipesys_cfg, priv->rx_reg_offset + MCTP_RX_FIFO_DATA1_OFFSET, &rx_pkt->hdr[1]);
                BUG_ON(err);
                err = regmap_write(pcie->pipesys_cfg, priv->rx_reg_offset + MCTP_RX_FIFO_CTRL_OFFSET, MCTP_RX_FIFO_POP_BIT);
                BUG_ON(err);
                dma_sync_single_for_cpu(pcie->pci.dev, priv->rx_dma_handle + priv->rx_idx*CBUF_INCR_SIZE(RX_CBUF_INCR),
                        CBUF_INCR_SIZE(RX_CBUF_INCR), DMA_FROM_DEVICE);
                memcpy(&rx_pkt->hdr[2], priv->rx_circular_buffer + priv->rx_idx*CBUF_INCR_SIZE(RX_CBUF_INCR), length);
                priv->rx_idx = (priv->rx_idx + 1) % priv->rx_ring_count;
                struct ls_pcie_mctp_client *client;
                client = find_rx_client(priv, rx_pkt);
                if(client)
                {
                    spin_lock_irqsave(&priv->clients_lock, flags);
                    list_move_tail(&rx_pkt->head, &client->rx_q);
                    spin_unlock_irqrestore(&priv->clients_lock, flags);
                    wake_up_interruptible(&client->wait_queue);
                }
            }
        }
    }

    return ret;
}

static void mctp_pkt_tx(struct ls_pcie_mctp *priv, struct mctp_pcie_tx_packet *tx_pkt)
{
    regmap_write(priv->pcie->pipesys_cfg, priv->tx_reg_offset + 4, tx_pkt->hdr[2]);
    regmap_write(priv->pcie->pipesys_cfg, priv->tx_reg_offset, tx_pkt->hdr[3]);
    ls_pcie_dma_read_write(priv->dma_write_chan, msgd_tx_addr, tx_pkt->payload_dma_addr, 
        tx_pkt->size, NULL, NULL, &priv->tx_completion, false);
}

static inline bool tx_trigger_condition(struct ls_pcie_mctp *priv)
{
    return !list_empty(&priv->tx_q);
}

static int tx_thread_func(void *param)
{
    struct ls_pcie_mctp *priv = (struct ls_pcie_mctp *)param;
    struct ls_pcie *pcie = priv->pcie;
    struct device *pcie_dev = pcie->pci.dev;
    unsigned long flags;
    init_waitqueue_head(&priv->tx_thread_wait_queue);
    while(!kthread_should_stop()){
        wait_event_interruptible(priv->tx_thread_wait_queue, tx_trigger_condition(priv));
        if(tx_trigger_condition(priv)) {
            struct mctp_pcie_tx_packet *cur_tx = list_first_entry(&priv->tx_q, struct mctp_pcie_tx_packet, head);
        	spin_lock_irqsave(&priv->clients_lock, flags);
            list_del(&cur_tx->head);
            spin_unlock_irqrestore(&priv->clients_lock, flags);
            mctp_pkt_tx(priv, cur_tx);
            dma_free_coherent(pcie_dev, sizeof(*cur_tx->payload), cur_tx->payload, cur_tx->payload_dma_addr);
            kfree(cur_tx);
        }
    }
    return 0;
}

static int ls_pcie_mctp_probe(struct platform_device *pdev)
{
	struct ls_pcie_mctp *priv;
    struct resource *rx_res;
    struct resource *tx_res;
	int ret,irq;
	struct device_node *parent = of_get_parent(pdev->dev.of_node);
    if (!parent) {
        dev_err(&pdev->dev, "Failed to get parent device node\n");
        return -ENODEV;
    }
    struct platform_device *parent_pdev = of_find_device_by_node(parent);
    if (!parent_pdev) {
        dev_err(&pdev->dev, "Failed to get parent platform device\n");
        return -ENODEV;
    }
    struct ls_pcie *pcie = platform_get_drvdata(parent_pdev);
    if (!pcie) {
        dev_err(&pdev->dev, "ls pcie not inited\n");
        return -EPROBE_DEFER;
    }    
	priv = devm_kzalloc(&pdev->dev, sizeof(*priv), GFP_KERNEL);
	if (!priv) {
        dev_err(&pdev->dev, "Failed to allocate memory for ls_pcie_mctp\n");
		return -ENOMEM;
	}

	rx_res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "rx");
    if (!rx_res) {
        dev_err(&pdev->dev, "Failed to get memory resource\n");
        return -ENODEV;
    }

    tx_res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "tx");
    if (!tx_res) {
        dev_err(&pdev->dev, "Failed to get memory resource\n");
        return -ENODEV;
    }

	irq = platform_get_irq(pdev, 0);
    if(irq<0) {
		dev_err(&pdev->dev, "cannot get irq\n");
        return irq;
    }
    ret = devm_request_irq(&pdev->dev, irq, ls_pcie_mctp_irq, IRQF_SHARED,
				dev_name(&pdev->dev), priv);
    if(ret<0) {
		dev_err(&pdev->dev, "cannot request irq\n");
        return ret;
    }

    priv->pcie = pcie;
    priv->dev = &pdev->dev;
    priv->rx_reg_offset = rx_res->start;
    priv->tx_reg_offset = tx_res->start;
    platform_set_drvdata(pdev, priv);

    priv->rx_buffer_size = pcie->pci.region_align;
    int order = get_order(priv->rx_buffer_size);
    priv->rx_circular_buffer = (void *)devm_get_free_pages(&pdev->dev, GFP_KERNEL,order);
    if (!priv->rx_circular_buffer) {
        dev_err(&pdev->dev, "Failed to remap MCTP RX buffer\n");
        return -ENOMEM;
    }

    priv->rx_idx = 0; 
    priv->rx_ring_count = priv->rx_buffer_size / CBUF_INCR_SIZE(RX_CBUF_INCR);

    struct mctp_pcie_rx_packet *rx_pkt = devm_kzalloc(&pdev->dev, priv->rx_ring_count*sizeof(*rx_pkt), GFP_KERNEL);
    if (!rx_pkt) {
        dev_err(&pdev->dev, "Failed to allocate rx packet buffer\n");
        return -ENOMEM;
    }
    INIT_LIST_HEAD(&priv->rx_packet_free_list);
    for (int i = 0; i < priv->rx_ring_count; i++) {
        list_add_tail(&rx_pkt[i].head, &priv->rx_packet_free_list);
    }

    priv->rx_dma_handle = dma_map_single(pcie->pci.dev,priv->rx_circular_buffer,priv->rx_buffer_size,DMA_FROM_DEVICE);
    if(dma_mapping_error(pcie->pci.dev, priv->rx_dma_handle)) {
        dev_err(&pdev->dev, "Failed to map MCTP RX buffer DMA\n");
        return -ENOMEM;
    }

    ret = ls_pcie_set_msgd_inbound_atu(pcie,RX_CBUF_INCR,priv->rx_buffer_size,priv->rx_dma_handle);
    if (ret) {
        dev_err(&pdev->dev, "Failed to set MSGD inbound ATU\n");
        goto dma_ummap;
    }

    ret = ls_pcie_set_msgd_outbound_atu(pcie);
    if (ret) {
        dev_err(&pdev->dev, "Failed to set MSGD outbound ATU\n");
        goto clear_ib_atu;
    }

    priv->dma_write_chan = ls_pcie_request_dma_chan(pcie, true);
    if (!priv->dma_write_chan) {
        dev_err(&pdev->dev, "Failed to request DMA write channel\n");
        ret = -ENODEV;
        goto clear_ob_atu;
    }

	priv->mctp_miscdev.parent = priv->dev;
	priv->mctp_miscdev.minor = MISC_DYNAMIC_MINOR;
	priv->mctp_miscdev.name = kasprintf(GFP_KERNEL, "linkedsemi-mctp@%llx", rx_res->start);
	priv->mctp_miscdev.fops = &ls_pcie_mctp_fops;
	ret = misc_register(&priv->mctp_miscdev);
	if (ret) {
		dev_err(&pdev->dev, "Failed to register miscdev\n");
		goto release_dma_chan;
	}

	INIT_LIST_HEAD(&priv->clients);
    INIT_LIST_HEAD(&priv->tx_q);
    spin_lock_init(&priv->clients_lock);

    regmap_write(pcie->pipesys_cfg, priv->rx_reg_offset + MCTP_RX_ATU_MATCH_MASK_OFFSET, 0xffffffff);
    regmap_write(pcie->pipesys_cfg, priv->rx_reg_offset + MCTP_RX_FIFO_CTRL_OFFSET, MCTP_RX_FIFO_WCLR_BIT | MCTP_RX_FIFO_RCLR_BIT);
    regmap_write(pcie->pipesys_cfg, priv->rx_reg_offset + MCTP_RX_FIFO_INT_OFFSET, MCTP_RX_FIFO_WARN_LEVEL_INT_MASK);
    priv->tx_thread = kthread_run(tx_thread_func, priv, "ls_pcie_mctp_tx_thread@%llx", rx_res->start);
    if (IS_ERR(priv->tx_thread)) {
        dev_err(&pdev->dev, "Failed to create tx thread\n");
        ret = PTR_ERR(priv->tx_thread);
        goto unregister_miscdev;
    }
    return 0;

unregister_miscdev:
    misc_deregister(&priv->mctp_miscdev);
release_dma_chan:
    ls_pcie_dma_release_chan(priv->dma_write_chan);
clear_ob_atu:
    ls_pcie_clear_msgd_outbound_atu(pcie);
clear_ib_atu:
    ls_pcie_clear_msgd_inbound_atu(pcie);
dma_ummap:
    dma_unmap_single(pcie->pci.dev, priv->rx_dma_handle, priv->rx_buffer_size, DMA_FROM_DEVICE);
    return ret;
}

static const struct of_device_id ls_pcie_mctp_match_table[] = {
	{ .compatible = "linkedsemi,ls-pcie-mctp", .data = NULL},
	{ }
};

static struct platform_driver ls_pcie_mctp_driver = {
	.driver	= {
		.name		= "ls-pcie-mctp",
		.of_match_table	= of_match_ptr(ls_pcie_mctp_match_table),
	},
	.probe	= ls_pcie_mctp_probe,
	.remove_new	= ls_pcie_mctp_remove,
};

static int __init ls_pcie_mctp_init(void)
{
	return platform_driver_register(&ls_pcie_mctp_driver);
}

static void __exit ls_pcie_mctp_exit(void)
{
	platform_driver_unregister(&ls_pcie_mctp_driver);
}

module_init(ls_pcie_mctp_init)
module_exit(ls_pcie_mctp_exit)

MODULE_DEVICE_TABLE(of, ls_pcie_mctp_match_table);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Linkedsemi PCIE MCTP driver");
