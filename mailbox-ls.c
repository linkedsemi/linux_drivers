
#include <linux/clk.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/mailbox_controller.h>
#include <linux/module.h>
#include <linux/of_device.h>
#include <linux/platform_device.h>
#include <linux/mfd/syscon.h>
#include <linux/regmap.h>

struct mbox_fifo_env {
    u32 buf;
    u16 rd_idx;
    u16 wr_idx;
    u16 length;
    u16 item_size;
};

struct chan_info {
    struct mbox_fifo_env *env;
    u16 width;
    u16 depth;
};

struct mbox_chan_info {
    struct chan_info tx;
    struct chan_info rx;
};

struct ls_mbox_priv { 
	struct mbox_controller mbox;
    struct mbox_chan_info *ch_info;
    phys_addr_t mbox_mem_phys;
    struct regmap *syscon_reg;
    u32 tx_trigger_offset;
    u32 tx_trigger_mask;
    u32 rx_intr_en_offset;
    u32 rx_intr_en_mask;
    u32 rx_intr_clr_offset;
    u32 rx_intr_clr_mask;
};

#define GET_WR_IDX(fifo) ((fifo)->wr_idx>=(fifo)->length?(fifo)->wr_idx - (fifo)->length:(fifo)->wr_idx)
#define GET_RD_IDX(fifo) ((fifo)->rd_idx>=(fifo)->length?(fifo)->rd_idx - (fifo)->length:(fifo)->rd_idx)

static inline void *chan_buf(struct chan_info *info)
{
    return (void *)info->env + sizeof(struct mbox_fifo_env);
}

static inline bool mbox_fifo_full(struct mbox_fifo_env *env)
{
    return abs(env->wr_idx-env->rd_idx) == env->length;
}

static inline bool mbox_fifo_empty(struct mbox_fifo_env *env)
{
    return env->wr_idx == env->rd_idx;
}

static bool tx_data_put(struct chan_info *info,void *data)
{
    if(mbox_fifo_full(info->env)) {
        return false;
    } else {
        struct mbox_fifo_env *ptr = info->env;
        void *buf = chan_buf(info);
        memcpy(buf + ptr->item_size * GET_WR_IDX(ptr), data, ptr->item_size);
        if(ptr->wr_idx + 1 == 2*ptr->length) {
            ptr->wr_idx = 0;
        } else {
            ptr->wr_idx = ptr->wr_idx + 1;
        }
        return true;
    }
}

static int ls_mbox_send_data(struct mbox_chan *chan, void *data)
{
    struct mbox_controller *mbox = chan->mbox;
    struct ls_mbox_priv *priv = container_of(mbox,struct ls_mbox_priv,mbox);
    int ch_idx = chan - mbox->chans;
    if(tx_data_put(&priv->ch_info[ch_idx].tx,data)==false)
    {
        dev_err(mbox->dev,"mbox ch %d tx fifo full", ch_idx);
        return -EBUSY;
    }
    regmap_update_bits(priv->syscon_reg,priv->tx_trigger_offset,priv->tx_trigger_mask,priv->tx_trigger_mask);
    return 0;

}

static const struct mbox_chan_ops ls_mbox_ops = {
	.send_data = ls_mbox_send_data,
    .flush = NULL,
	.startup = NULL,
	.shutdown = NULL,
    .last_tx_done = NULL,
    .peek_data = NULL,
};

static bool rx_data_peek(struct chan_info *info,void **data)
{
    if(mbox_fifo_empty(info->env)) {
        return false;
    } else {
        struct mbox_fifo_env *ptr = info->env;
        void *buf = chan_buf(info);
        *data = buf + ptr->item_size * GET_RD_IDX(ptr);
        return true;
    }
}

static void rx_data_drop(struct chan_info *info)
{
    struct mbox_fifo_env *ptr = info->env;
    if (ptr->rd_idx + 1 == 2 * ptr->length) {
        ptr->rd_idx = 0;
    } else {
        ptr->rd_idx = ptr->rd_idx + 1;
    }
}

static void mbox_rx(struct ls_mbox_priv *priv,int ch_idx)
{
    void *data;
    while(1) {
        if(rx_data_peek(&priv->ch_info[ch_idx].rx, &data)) {
            mbox_chan_received_data(&priv->mbox.chans[ch_idx],data);
            rx_data_drop(&priv->ch_info[ch_idx].rx);
        }else {
            break;
        }
    }
}

static irqreturn_t ls_mbox_irq(int irq, void *p)
{
    struct ls_mbox_priv *priv = p;
    regmap_update_bits(priv->syscon_reg,priv->rx_intr_clr_offset,priv->rx_intr_clr_mask,priv->rx_intr_clr_mask);
    for(int i=0; i < priv->mbox.num_chans; ++i)
    {
        mbox_rx(priv,i);
    }
    return IRQ_HANDLED;
}

static int count_clients_in_dt(struct device_node *controller_dn)
{
    struct device_node *client_dn;
    int count = 0;
    for_each_node_with_property(client_dn,"mboxes") {
		if (!of_device_is_available(client_dn))
			continue;
        count++;
        // int num = of_count_phandle_with_args(client_dn,
		// 				"mboxes", "#mbox-cells");
        // for(int i = 0; i<num; ++i)
        // {
        //     struct of_phandle_args args;
        //     if (of_parse_phandle_with_args(client_dn, "mboxes",
        //                                 "#mbox-cells", i, &args))
        //         continue;
        //     if(args.np == controller_dn) {
        //         count++;
        //     }
        //     of_node_put(args.np);
        // }
    }
    return count;
}

static int collect_mbox_channels_info(struct ls_mbox_priv *priv,struct resource *res)
{
    struct device_node *client_dn;
    for_each_node_with_property(client_dn,"mboxes") {
		if (!of_device_is_available(client_dn))
			continue;
        int tx = of_property_match_string(client_dn,"mbox-names","tx");
        int rx = of_property_match_string(client_dn,"mbox-names","rx");
        struct of_phandle_args tx_args,rx_args;
        if(of_parse_phandle_with_args(client_dn,"mboxes","#mbox-cells",tx,&tx_args))
        {
            dev_err(priv->mbox.dev,"mbox %s tx args error\n",client_dn->name);
            return -EINVAL;
        }
        of_node_put(tx_args.np);
        if(of_parse_phandle_with_args(client_dn,"mboxes","#mbox-cells",rx,&rx_args))
        {
            dev_err(priv->mbox.dev,"mbox %s rx args error\n",client_dn->name);
            return -EINVAL;
        }
        of_node_put(rx_args.np);
        if(tx_args.args[0]>=priv->mbox.num_chans || rx_args.args[0]>=priv->mbox.num_chans)
        {
            return -EINVAL;
        }
        priv->ch_info[tx_args.args[0]].tx.width = tx_args.args[1];
        priv->ch_info[tx_args.args[0]].tx.depth = tx_args.args[2];
        priv->ch_info[rx_args.args[0]].rx.width = rx_args.args[1];
        priv->ch_info[rx_args.args[0]].rx.depth = rx_args.args[2];
        dev_info(priv->mbox.dev,"tx channel %d, width %d, depth %d, rx channel %d, width %d, depth %d\n",
            tx_args.args[0],tx_args.args[1],tx_args.args[2],rx_args.args[0],rx_args.args[1],rx_args.args[2]);
    }
    void *mem = devm_ioremap_resource(priv->mbox.dev,res);
    for(int i=0; i<priv->mbox.num_chans; ++i)
    {
        priv->ch_info[i].tx.env = mem;
        if(priv->ch_info[i].tx.width != ((struct mbox_fifo_env *)mem)->item_size ||
            priv->ch_info[i].tx.depth != ((struct mbox_fifo_env *)mem)->length)
        {
            dev_err(priv->mbox.dev,"mbox channel %d tx params incompatible\n",i);
            return -EINVAL;
        }
        mem += ALIGN(sizeof(struct mbox_fifo_env) + priv->ch_info[i].tx.width * priv->ch_info[i].tx.depth,4);
        priv->ch_info[i].rx.env = mem;
        mem += ALIGN(sizeof(struct mbox_fifo_env) + priv->ch_info[i].rx.width * priv->ch_info[i].rx.depth,4);
        if(priv->ch_info[i].rx.width != ((struct mbox_fifo_env *)mem)->item_size ||
            priv->ch_info[i].rx.depth != ((struct mbox_fifo_env *)mem)->length)
        {
            dev_err(priv->mbox.dev,"mbox channel %d rx params incompatible\n",i);
            return -EINVAL;
        }    
    }
    return 0;
}

static struct mbox_chan *ls_mbox_xlate(struct mbox_controller *mbox,const struct of_phandle_args *sp)
{
    return &mbox->chans[sp->args[0]];
}

static int ls_mbox_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
    struct ls_mbox_priv *priv = devm_kzalloc(dev,sizeof(*priv),GFP_KERNEL);
    if(!priv) {
        dev_err(dev, "Failed to allocate memory for ls-mbox\n");
        return -ENOMEM;
    }
    priv->mbox.dev = dev;
    priv->mbox.ops = &ls_mbox_ops;
    priv->mbox.num_chans = count_clients_in_dt(dev->of_node);
    priv->mbox.chans = devm_kcalloc(dev,priv->mbox.num_chans,sizeof(*priv->mbox.chans),GFP_KERNEL);
    if(!priv->mbox.chans) {
        dev_err(dev, "Failed to allocate memory for ls-mbox channels\n");
        return -ENOMEM;
    }
    priv->mbox.of_xlate = ls_mbox_xlate;

    priv->ch_info = devm_kcalloc(dev,priv->mbox.num_chans,sizeof(*priv->ch_info),GFP_KERNEL);
    if(!priv->ch_info) {
        dev_err(dev, "Failed to allocate memory for ls-mbox channels info\n");
        return -ENOMEM;
    }

    priv->syscon_reg = syscon_regmap_lookup_by_phandle(dev->of_node, "regmap");
    if(IS_ERR(priv->syscon_reg)) {
        dev_err(dev, "Failed to get ls-mbox regmap\n");
        return PTR_ERR(priv->syscon_reg);
    }

    struct resource *res = platform_get_resource(pdev,IORESOURCE_MEM,0);
    if(!res) {
        dev_err(dev,"Fail to get ls-mbox share memory\n");
        return -EINVAL;
    }

    if(collect_mbox_channels_info(priv,res))
    {
        dev_err(dev, "Failed to get ls-mbox channels info\n");
        return -EINVAL;
    }

    if(of_property_read_u32(dev->of_node,"tx-trigger-offset",&priv->tx_trigger_offset))
    {
        dev_err(dev,"Failed to get ls-mbox tx-trigger-offset");
        return -EINVAL;
    }
    if(of_property_read_u32(dev->of_node,"tx-trigger-mask",&priv->tx_trigger_mask))
    {
        dev_err(dev,"Failed to get ls-mbox tx-trigger-mask");
        return -EINVAL;
    }

    if(of_property_read_u32(dev->of_node,"rx-intr-en-offset",&priv->rx_intr_en_offset))
    {
        dev_err(dev,"Failed to get ls-mbox offset");
        return -EINVAL;
    }
    if(of_property_read_u32(dev->of_node,"rx-intr-en-mask",&priv->rx_intr_en_mask))
    {
        dev_err(dev,"Failed to get ls-mbox mask");
        return -EINVAL;
    }

    if(of_property_read_u32(dev->of_node,"rx-intr-clr-offset",&priv->rx_intr_clr_offset))
    {
        dev_err(dev,"Failed to get ls-mbox offset");
        return -EINVAL;
    }
    if(of_property_read_u32(dev->of_node,"rx-intr-clr-mask",&priv->rx_intr_clr_mask))
    {
        dev_err(dev,"Failed to get ls-mbox mask");
        return -EINVAL;
    }

	platform_set_drvdata(pdev, priv);

    int irq = platform_get_irq(pdev, 0);
    if(irq < 0) {
		dev_err(dev, "cannot get ls-mbox irq\n");
        return irq;
    }

    int ret = devm_request_irq(dev,irq,ls_mbox_irq,IRQF_SHARED,dev_name(dev),priv);
    if(ret < 0) {
        dev_err(dev,"Fail to request ls-mbox irq\n");
        return ret;
    }
    regmap_update_bits(priv->syscon_reg,priv->rx_intr_en_offset,priv->rx_intr_en_mask,priv->rx_intr_en_mask);
    return devm_mbox_controller_register(dev,&priv->mbox);
}

static const struct of_device_id ls_mbox_dt_ids[] = {
	{ .compatible = "linkedsemi,ls-mbox" },
	{}
};
MODULE_DEVICE_TABLE(of, ls_mbox_dt_ids);

static struct platform_driver ls_mbox_driver = {
	.probe		= ls_mbox_probe,
	.driver = {
		.name	= "linkedsemi-mbox",
		.of_match_table = ls_mbox_dt_ids,
	},
};
module_platform_driver(ls_mbox_driver);

MODULE_DESCRIPTION("LINKEDSEMI MAILBOX DRIVER");
MODULE_LICENSE("GPL");