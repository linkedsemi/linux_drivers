#ifndef __VHUB_DEBUG_H__
#define __VHUB_DEBUG_H__

struct ls_vhub;
struct ls_vhub_dev;
struct ls_vhub_ep;

#ifdef CONFIG_DEBUG_FS

// 根目录创建
int  ls_vhub_debugfs_init(struct ls_vhub *vhub);
void ls_vhub_debugfs_exit(struct ls_vhub *vhub);

// 具体设备挂到 vhub 上
int  ls_vhub_dev_debugfs_init(struct ls_vhub_dev *dev);
void ls_vhub_dev_debugfs_exit(struct ls_vhub_dev *dev);

// ep 挂到具体设备身上
int  ls_vhub_ep_debugfs_create_dir(struct ls_vhub_ep *ep);
void ls_vhub_ep_debugfs_remove_dir(struct ls_vhub_ep *ep);

#else

static inline int  ls_vhub_debugfs_init(struct ls_vhub *vhub) {return 0;}
static inline void  ls_vhub_debugfs_exit(struct ls_vhub *vhub) {return 0;}

static inline int  ls_vhub_dev_debugfs_init(struct ls_vhub *vhub) {return 0;}
static inline void  ls_vhub_dev_debugfs_exit(struct ls_vhub *vhub) {return 0;}

static inline int  ls_vhub_ep_debugfs_create_dir(struct ls_vhub *vhub) {return 0;}
static inline void  ls_vhub_ep_debugfs_remove_dir(struct ls_vhub *vhub) {return 0;}

#endif


#endif //__VHUB_DEBUG_H__
