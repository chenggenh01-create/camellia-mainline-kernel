// SPDX-License-Identifier: GPL-2.0-only
#include <linux/list.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/spinlock.h>
#include <linux/vmalloc.h>
#include <linux/workqueue.h>
#include <media/v4l2-device.h>
#include <media/v4l2-fh.h>
#include <media/v4l2-ioctl.h>
#include <media/videobuf2-v4l2.h>
#include <media/videobuf2-vmalloc.h>

#include "camellia-camera-probe.h"
#include "camellia-receiver-probe.h"

#define CAMELLIA_WIDTH		(CAMELLIA_RAW_WIDTH / 4)
#define CAMELLIA_HEIGHT		(CAMELLIA_RAW_HEIGHT / 4)
#define CAMELLIA_STRIDE		(CAMELLIA_WIDTH * 2)
#define CAMELLIA_SIZE		(CAMELLIA_STRIDE * CAMELLIA_HEIGHT)

struct camellia_buffer {
	struct vb2_v4l2_buffer vb;
	struct list_head list;
};

struct camellia_video {
	struct v4l2_device v4l2;
	struct video_device video;
	struct vb2_queue queue;
	struct mutex lock;
	spinlock_t queue_lock;
	struct list_head pending;
	struct work_struct capture;
	void *raw;
	u32 sequence;
	bool running;
};

static struct camellia_video camera_video;

static void camellia_yuv_pixel(const u8 *top, const u8 *bottom, int *y, int *u, int *v)
{
	/* Each RAW10 group starts with the upper eight bits of four samples. */
	int blue = top[0], green = (top[1] + bottom[0]) / 2, red = bottom[1];

	*y = ((66 * red + 129 * green + 25 * blue + 128) >> 8) + 16;
	*u = ((-38 * red - 74 * green + 112 * blue + 128) >> 8) + 128;
	*v = ((112 * red - 94 * green - 18 * blue + 128) >> 8) + 128;
}

static void camellia_raw_to_yuyv(const u8 *raw, u8 *output)
{
	unsigned int y, x;

	for (y = 0; y < CAMELLIA_HEIGHT; y++) {
		const u8 *top = raw + y * 4 * CAMELLIA_RAW_STRIDE;
		const u8 *bottom = top + CAMELLIA_RAW_STRIDE;

		for (x = 0; x < CAMELLIA_WIDTH; x += 2) {
			int y0, u0, v0, y1, u1, v1;

			camellia_yuv_pixel(top, bottom, &y0, &u0, &v0);
			camellia_yuv_pixel(top + 5, bottom + 5, &y1, &u1, &v1);
			*output++ = y0;
			*output++ = (u0 + u1) / 2;
			*output++ = y1;
			*output++ = (v0 + v1) / 2;
			top += 10;
			bottom += 10;
		}
	}
}

static void camellia_capture_work(struct work_struct *work)
{
	struct camellia_video *cam = container_of(work, struct camellia_video, capture);
	struct camellia_buffer *buffer;
	unsigned long flags;
	int ret, attempt;

	for (;;) {
		spin_lock_irqsave(&cam->queue_lock, flags);
		if (!cam->running || list_empty(&cam->pending)) {
			spin_unlock_irqrestore(&cam->queue_lock, flags);
			return;
		}
		buffer = list_first_entry(&cam->pending, struct camellia_buffer, list);
		list_del_init(&buffer->list);
		spin_unlock_irqrestore(&cam->queue_lock, flags);

		for (attempt = 0; attempt < 3; attempt++) {
			ret = camellia_camera_frame(cam->raw);
			if ((ret != -EIO && ret != -ETIMEDOUT) || !READ_ONCE(cam->running))
				break;
		}
		if (ret) {
			v4l2_err(&cam->v4l2, "rear camera capture failed: %d\n", ret);
			camellia_camera_stop();
			vb2_buffer_done(&buffer->vb.vb2_buf, VB2_BUF_STATE_ERROR);
			vb2_queue_error(&cam->queue);
			spin_lock_irqsave(&cam->queue_lock, flags);
			cam->running = false;
			spin_unlock_irqrestore(&cam->queue_lock, flags);
			return;
		}
		camellia_raw_to_yuyv(cam->raw, vb2_plane_vaddr(&buffer->vb.vb2_buf, 0));
		buffer->vb.vb2_buf.timestamp = ktime_get_ns();
		buffer->vb.sequence = cam->sequence++;
		buffer->vb.field = V4L2_FIELD_NONE;
		vb2_buffer_done(&buffer->vb.vb2_buf, VB2_BUF_STATE_DONE);
		cond_resched();
	}
}

static int camellia_queue_setup(struct vb2_queue *queue, unsigned int *buffers,
				unsigned int *planes, unsigned int sizes[],
				struct device *devices[])
{
	if (*planes)
		return *planes == 1 && sizes[0] >= CAMELLIA_SIZE ? 0 : -EINVAL;
	*planes = 1;
	sizes[0] = CAMELLIA_SIZE;
	return 0;
}

static int camellia_buffer_prepare(struct vb2_buffer *vb)
{
	if (vb2_plane_size(vb, 0) < CAMELLIA_SIZE || !vb2_plane_vaddr(vb, 0))
		return -EINVAL;
	vb2_set_plane_payload(vb, 0, CAMELLIA_SIZE);
	return 0;
}

static void camellia_buffer_queue(struct vb2_buffer *vb)
{
	struct camellia_video *cam = vb2_get_drv_priv(vb->vb2_queue);
	struct camellia_buffer *buffer = container_of(to_vb2_v4l2_buffer(vb),
						      struct camellia_buffer, vb);
	unsigned long flags;

	spin_lock_irqsave(&cam->queue_lock, flags);
	list_add_tail(&buffer->list, &cam->pending);
	if (cam->running)
		schedule_work(&cam->capture);
	spin_unlock_irqrestore(&cam->queue_lock, flags);
}

static void camellia_return_pending(struct camellia_video *cam, enum vb2_buffer_state state)
{
	struct camellia_buffer *buffer, *next;

	list_for_each_entry_safe(buffer, next, &cam->pending, list) {
		list_del_init(&buffer->list);
		vb2_buffer_done(&buffer->vb.vb2_buf, state);
	}
}

static int camellia_start_streaming(struct vb2_queue *queue, unsigned int count)
{
	struct camellia_video *cam = vb2_get_drv_priv(queue);
	unsigned long flags;
	int ret;

	cam->raw = vmalloc(CAMELLIA_RAW_SIZE);
	if (!cam->raw) {
		ret = -ENOMEM;
		goto return_buffers;
	}
	ret = camellia_camera_start();
	if (ret) {
		vfree(cam->raw);
		cam->raw = NULL;
		goto return_buffers;
	}

	cam->sequence = 0;
	spin_lock_irqsave(&cam->queue_lock, flags);
	cam->running = true;
	schedule_work(&cam->capture);
	spin_unlock_irqrestore(&cam->queue_lock, flags);
	return 0;

return_buffers:
	camellia_return_pending(cam, VB2_BUF_STATE_QUEUED);
	return ret;
}

static void camellia_stop_streaming(struct vb2_queue *queue)
{
	struct camellia_video *cam = vb2_get_drv_priv(queue);
	unsigned long flags;

	spin_lock_irqsave(&cam->queue_lock, flags);
	cam->running = false;
	spin_unlock_irqrestore(&cam->queue_lock, flags);
	cancel_work_sync(&cam->capture);
	camellia_camera_stop();
	vfree(cam->raw);
	cam->raw = NULL;
	camellia_return_pending(cam, VB2_BUF_STATE_ERROR);
}

static const struct vb2_ops camellia_queue_ops = {
	.queue_setup = camellia_queue_setup,
	.buf_prepare = camellia_buffer_prepare,
	.buf_queue = camellia_buffer_queue,
	.start_streaming = camellia_start_streaming,
	.stop_streaming = camellia_stop_streaming,
};

static int camellia_querycap(struct file *file, void *private, struct v4l2_capability *cap)
{
	strscpy(cap->driver, "camellia-camera", sizeof(cap->driver));
	strscpy(cap->card, "Camellia Rear Camera", sizeof(cap->card));
	strscpy(cap->bus_info, "platform:camellia-camera", sizeof(cap->bus_info));
	return 0;
}

static int camellia_enum_format(struct file *file, void *private, struct v4l2_fmtdesc *format)
{
	if (format->index)
		return -EINVAL;
	format->pixelformat = V4L2_PIX_FMT_YUYV;
	return 0;
}

static int camellia_enum_input(struct file *file, void *private, struct v4l2_input *input)
{
	if (input->index)
		return -EINVAL;
	strscpy(input->name, "Rear camera", sizeof(input->name));
	input->type = V4L2_INPUT_TYPE_CAMERA;
	return 0;
}

static int camellia_get_input(struct file *file, void *private, unsigned int *index)
{
	*index = 0;
	return 0;
}

static int camellia_set_input(struct file *file, void *private, unsigned int index)
{
	return index ? -EINVAL : 0;
}

static int camellia_get_format(struct file *file, void *private, struct v4l2_format *format)
{
	format->fmt.pix = (struct v4l2_pix_format) {
		.width = CAMELLIA_WIDTH,
		.height = CAMELLIA_HEIGHT,
		.pixelformat = V4L2_PIX_FMT_YUYV,
		.field = V4L2_FIELD_NONE,
		.bytesperline = CAMELLIA_STRIDE,
		.sizeimage = CAMELLIA_SIZE,
		.colorspace = V4L2_COLORSPACE_SMPTE170M,
		.ycbcr_enc = V4L2_YCBCR_ENC_601,
		.quantization = V4L2_QUANTIZATION_LIM_RANGE,
	};
	return 0;
}

static int camellia_set_format(struct file *file, void *private, struct v4l2_format *format)
{
	if (vb2_is_busy(video_devdata(file)->queue))
		return -EBUSY;
	return camellia_get_format(file, private, format);
}

static int camellia_enum_framesizes(struct file *file, void *private,
				    struct v4l2_frmsizeenum *size)
{
	if (size->index || size->pixel_format != V4L2_PIX_FMT_YUYV)
		return -EINVAL;
	size->type = V4L2_FRMSIZE_TYPE_DISCRETE;
	size->discrete.width = CAMELLIA_WIDTH;
	size->discrete.height = CAMELLIA_HEIGHT;
	return 0;
}

static const struct v4l2_ioctl_ops camellia_video_ioctl_ops = {
	.vidioc_querycap = camellia_querycap,
	.vidioc_enum_input = camellia_enum_input,
	.vidioc_g_input = camellia_get_input,
	.vidioc_s_input = camellia_set_input,
	.vidioc_enum_fmt_vid_cap = camellia_enum_format,
	.vidioc_enum_framesizes = camellia_enum_framesizes,
	.vidioc_g_fmt_vid_cap = camellia_get_format,
	.vidioc_try_fmt_vid_cap = camellia_get_format,
	.vidioc_s_fmt_vid_cap = camellia_set_format,
	.vidioc_reqbufs = vb2_ioctl_reqbufs,
	.vidioc_create_bufs = vb2_ioctl_create_bufs,
	.vidioc_prepare_buf = vb2_ioctl_prepare_buf,
	.vidioc_querybuf = vb2_ioctl_querybuf,
	.vidioc_qbuf = vb2_ioctl_qbuf,
	.vidioc_dqbuf = vb2_ioctl_dqbuf,
	.vidioc_streamon = vb2_ioctl_streamon,
	.vidioc_streamoff = vb2_ioctl_streamoff,
};

static const struct v4l2_file_operations camellia_video_fops = {
	.owner = THIS_MODULE,
	.open = v4l2_fh_open,
	.release = vb2_fop_release,
	.read = vb2_fop_read,
	.poll = vb2_fop_poll,
	.mmap = vb2_fop_mmap,
	.unlocked_ioctl = video_ioctl2,
};

static int __init camellia_video_init(void)
{
	struct camellia_video *cam = &camera_video;
	int ret;

	mutex_init(&cam->lock);
	spin_lock_init(&cam->queue_lock);
	INIT_LIST_HEAD(&cam->pending);
	INIT_WORK(&cam->capture, camellia_capture_work);
	strscpy(cam->v4l2.name, "camellia-camera", sizeof(cam->v4l2.name));
	ret = v4l2_device_register(NULL, &cam->v4l2);
	if (ret)
		return ret;

	cam->queue.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
	cam->queue.io_modes = VB2_MMAP | VB2_READ;
	cam->queue.drv_priv = cam;
	cam->queue.buf_struct_size = sizeof(struct camellia_buffer);
	cam->queue.ops = &camellia_queue_ops;
	cam->queue.mem_ops = &vb2_vmalloc_memops;
	cam->queue.timestamp_flags = V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC;
	cam->queue.lock = &cam->lock;
	cam->queue.min_queued_buffers = 1;
	ret = vb2_queue_init(&cam->queue);
	if (ret)
		goto unregister_v4l2;

	strscpy(cam->video.name, "Camellia Rear Camera", sizeof(cam->video.name));
	cam->video.v4l2_dev = &cam->v4l2;
	cam->video.fops = &camellia_video_fops;
	cam->video.ioctl_ops = &camellia_video_ioctl_ops;
	cam->video.queue = &cam->queue;
	cam->video.lock = &cam->lock;
	cam->video.release = video_device_release_empty;
	cam->video.device_caps = V4L2_CAP_VIDEO_CAPTURE | V4L2_CAP_READWRITE |
				 V4L2_CAP_STREAMING;
	ret = video_register_device(&cam->video, VFL_TYPE_VIDEO, -1);
	if (!ret)
		return 0;

	vb2_queue_release(&cam->queue);
unregister_v4l2:
	v4l2_device_unregister(&cam->v4l2);
	return ret;
}

static void __exit camellia_video_exit(void)
{
	struct camellia_video *cam = &camera_video;

	vb2_video_unregister_device(&cam->video);
	v4l2_device_unregister(&cam->v4l2);
}

module_init(camellia_video_init);
module_exit(camellia_video_exit);
MODULE_DESCRIPTION("Camellia QTech OV48B V4L2 capture");
MODULE_LICENSE("GPL");
