#ifndef _gcn64_priv_h__
#define _gcn64_priv_h__

#include "hidapi.h"
#include "gcn64.h"

struct gcn64_list_ctx {
	struct hid_device_info *devs, *cur_dev;
};

typedef struct _gcn64_hdl_t {
	hid_device *hdev;
	int report_size;
	struct gcn64_adapter_caps caps;
	/* The last exchange's steps: sending the request, then polling for the answer. */
	int64_t last_send_us;
	int64_t last_answer_us;
	int last_polls;
	/* Short requests (gcn64_exchangeShort): the learned wait before the first
	 * poll, when the last request started, and counts for the log. */
	int answer_wait_us;
	int64_t last_start_us;
	unsigned int short_requests, short_waited, short_first_empty;
} *gcn64_hdl_t;

#endif
