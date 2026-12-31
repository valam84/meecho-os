#define _SYSTEM 1	/* the kernel's answers are negative */
#include <minix/config.h>
#include <minix/const.h>
#include <minix/usb.h>
#include <minix/com.h>
#include <minix/safecopies.h>
#include <minix/sysutil.h>
#include <minix/ds.h>
#include <stdlib.h>
#include <errno.h>
#include <string.h>

static struct usb_urb * pending_urbs = NULL;
/*
 * The host controller driver, or 0 while there is none: it died, and the
 * directory service has not named its successor yet.
 */
static endpoint_t hcd_ep;
static char client_name[M_PATH_STRING_MAX];

/* The devices this driver was given, to take back when their HCD is gone. */
#define MAX_DEVS 32
static unsigned devs[MAX_DEVS];
static int ndevs;

static void _usb_urb_complete(struct usb_driver *ud, unsigned int urb_id);

/*****************************************************************************
 *         usb_send_urb                                                      *
 ****************************************************************************/
int usb_send_urb(struct usb_urb* urb)
{
	message msg;
	int res;
	cp_grant_id_t gid;
	if (urb == NULL) {
		return EINVAL;
	}

	if (hcd_ep == 0) {
		return ENODEV;
	}

	/* setup grant */
	gid = cpf_grant_direct(hcd_ep,(vir_bytes) &urb->dev_id,
	         urb->urb_size - sizeof(void*),CPF_WRITE|CPF_READ);
	
	if (gid == -1) {
		printf("usb_send_urb: grant failed: "
		      "cpf_grant_direct(%d,%p,%zu)\n", hcd_ep, urb, urb->urb_size);
		return EINVAL;
	}
	
	urb->gid = gid; 
	
	/* prepare message */
	msg.m_type         = USB_RQ_SEND_URB;
	msg.USB_GRANT_ID   = gid;
	msg.USB_GRANT_SIZE = urb->urb_size-sizeof(void*);
		
	/* send message */
	res = ipc_sendrec(hcd_ep, &msg);

	if (res == EDEADSRCDST) {
		/* Its successor is announced: usb_hcd_news(). */
		cpf_revoke(gid);
		return ENODEV;
	}

	if (res != 0) {
		panic("usb_send_urb: could not talk to hcd: %d", res);
	}
	
	if (msg.m_type != USB_REPLY) {
		panic("usb_send_urb: got illegal response from hcd: %d", msg.m_type);
	}

	if (msg.USB_RESULT != 0) {
		panic("usb_send_urb: hcd could not enqueue URB: %ld", msg.USB_RESULT);
	}
	
	/* everything ok, add urb to pending_urbs */
	urb->urb_id = msg.USB_URB_ID;
	urb->next = pending_urbs;
	pending_urbs = urb;
	
	/* done. */

	/* (The HCD will send us a message when the URB is completed.) */

	return res;
}

/*****************************************************************************
 *         usb_cancle_urb                                                    *
 ****************************************************************************/
int usb_cancle_urb(struct usb_urb* urb)
{
	int res;
	message msg;

	if (urb == NULL) {
		panic("usb_send_urb: urb == NULL!");
	}
	
	if (urb->urb_id == USB_INVALID_URB_ID || hcd_ep == 0) {
		return EINVAL;
	}

	/* prepare message */
	msg.m_type       = USB_RQ_CANCEL_URB;
	msg.USB_URB_ID = urb->urb_id;

	/* send message */
	res = ipc_sendrec(hcd_ep, &msg);

	if (res == EDEADSRCDST)
		return ENODEV;
	
	if (res != 0) {
		panic("usb_cancle_urb: could not talk to hcd: %d", res);
	}

	if (msg.m_type != USB_REPLY) {
		panic("usb_cancle_urb: got illegal response from hcd: %d", msg.m_type);
	}

	if (msg.USB_RESULT != 0) {
		panic("usb_cancle_urb: got illegal response from hcd: %d", msg.m_type);
	}
	
	res = msg.USB_RESULT;

	/* done. */
	return res; 
}

/*****************************************************************************
 *         usb_find_hcd                                                      *
 ****************************************************************************/
/*
 * The host controller driver this client belongs to: the service labelled
 * "usbd", or whatever the client's own hcd= argument names.  A PC has more
 * than one controller, each with its own driver and its own clients.
 */
static void hcd_label(char *label, size_t size)
{
	strlcpy(label, "usbd", size);
	(void)env_get_param("hcd", label, size);
}

int usb_find_hcd(endpoint_t *endpt)
{
	char label[DS_MAX_KEYLEN];

	hcd_label(label, sizeof(label));
	return ds_retrieve_label_endpt(label, endpt);
}

/*
 * Say hello to the HCD that carries the label now.  Dead already is an
 * answer: there will be news of the next one.
 */
static int hello(void)
{
	endpoint_t ep;
	message msg;
	int res;

	hcd_ep = 0;
	if ((res = usb_find_hcd(&ep)) != 0)
		return res;

	memset(&msg, 0, sizeof(msg));
	msg.m_type = USB_RQ_INIT;
	strlcpy(msg.USB_RB_INIT_NAME, client_name, M_PATH_STRING_MAX);

	res = ipc_sendrec(ep, &msg);
	if (res == EDEADSRCDST)
		return res;
	if (res != 0)
		panic("usb_init: can't talk to USB: %d", res);
	if (msg.m_type != USB_REPLY)
		panic("usb_init: bad reply from USB: %d", msg.m_type);
	if (msg.USB_RESULT != 0)
		panic("usb_init: init failed: %ld", msg.USB_RESULT);

	hcd_ep = ep;
	return 0;
}

/*****************************************************************************
 *         usb_init                                                          *
 ****************************************************************************/
int usb_init(char *name) 
{
	char label[DS_MAX_KEYLEN], key[DS_MAX_KEYLEN + 2];
	endpoint_t ep;
	int res;

	strlcpy(client_name, name, sizeof(client_name));

	/*
	 * Asked for before the HCD is looked up, so that nothing falls
	 * between.  Without it a client goes on with an HCD that crashed
	 * only by being restarted itself.
	 */
	hcd_label(label, sizeof(label));
	snprintf(key, sizeof(key), "^%s$", label);
	res = ds_subscribe(key, DSF_TYPE_LABEL | DSF_OVERWRITE);
	if (res != 0)
		printf("usb_init: no news of \"%s\" to be had: %d\n", label,
		    res);

	if ((res = usb_find_hcd(&ep)) != 0)
		panic("usb_init: no USB host controller driver: %d", res);

	if (hello() != 0)
		printf("usb_init: \"%s\" is down; waiting for it\n", label);

	return 0;
}

/*****************************************************************************
 *         usb_hcd                                                           *
 ****************************************************************************/
/* Whom to expect messages from: the HCD in use, or NONE. */
endpoint_t usb_hcd(void)
{
	return hcd_ep == 0 ? NONE : hcd_ep;
}

/*****************************************************************************
 *         usb_hcd_news                                                      *
 ****************************************************************************/
/*
 * To be called on a notification from the directory service: the label of
 * the HCD was published, so an HCD has started under it.  The devices and
 * transfers of the one before are gone: each transfer ends with ENODEV and
 * each device is withdrawn, as if all of them had been pulled out, and the
 * new HCD is told that this driver is here.
 */
void usb_hcd_news(struct usb_driver *ud)
{
	struct usb_urb *urb;
	char key[DS_MAX_KEYLEN];
	int n = 0, type;

	while (ds_check(key, &type, NULL) == OK)
		n++;
	if (n == 0)
		return;

	hcd_ep = 0;

	while ((urb = pending_urbs) != NULL) {
		pending_urbs = urb->next;
		urb->next = NULL;
		cpf_revoke(urb->gid);
		urb->status = ENODEV;
		urb->actual_length = 0;
		ud->urb_completion(urb);
	}
	while (ndevs > 0)
		ud->disconnect_device(devs[--ndevs]);

	(void)hello();
}

/*****************************************************************************
 *      _usb_urb_complete                                                    *
 ****************************************************************************/
static void _usb_urb_complete(struct usb_driver *ud, unsigned int urb_id)
{
	/* find the corresponding URB in the urb_pending list. */
	struct usb_urb * urb = NULL;
	if (pending_urbs != NULL) {
		if (pending_urbs->urb_id == urb_id) {
			urb = pending_urbs;
			pending_urbs = urb->next;
		} else {
			struct usb_urb *u = pending_urbs;
			while (u->next) {
				if (u->next->urb_id == urb_id) {
					urb       = u->next;
					u->next   = u->next->next;
					urb->next = NULL;
					break;
				}
				u = u->next;
			}
		}
	}

	/* Did we find a URB? */
	if (urb != NULL) {
		/* revoke grant */
		cpf_revoke(urb->gid);
		/* call completion handler */
#if 0
		dump_urb(urb);
#endif
		ud->urb_completion(urb);
	} else {
		printf("WARN: _usb_urb_complete: did not find URB with ID %u",
		    urb_id);
	}
}

static void dev_remove(unsigned int id)
{
	int i;

	for (i = 0; i < ndevs; i++)
		if (devs[i] == id) {
			devs[i] = devs[--ndevs];
			return;
		}
}

static void dev_add(unsigned int id)
{
	dev_remove(id);
	if (ndevs < MAX_DEVS)
		devs[ndevs++] = id;
	else
		printf("libusb: more than %d devices\n", MAX_DEVS);
}

/*****************************************************************************
 *         usb_handle_msg                                                    *
 ****************************************************************************/
int usb_handle_msg(struct usb_driver *ud, message *msg)
{
	/* 
	 * we expect kind of messages:
	 *  - new usb device
	 *  - removed device
	 *  - URB completed 
	 * 
	 * NOTE: the hcd driver doesn't expect replies for these messages.
	 */

	if (!ud) {
		return -1;
	}

	/* Left over from an HCD that is no more. */
	if (msg->m_source != hcd_ep)
		return 0;

	switch(msg->m_type) {
		case USB_COMPLETE_URB:
			_usb_urb_complete(ud, (unsigned int)msg->USB_URB_ID);
			return 0;
		case USB_ANNOUCE_DEV:
			dev_add((unsigned int)msg->USB_DEV_ID);
			ud->connect_device(msg->USB_DEV_ID, msg->USB_INTERFACES);
			return 0;
		case USB_WITHDRAW_DEV:
			dev_remove((unsigned int)msg->USB_DEV_ID);
			ud->disconnect_device(msg->USB_DEV_ID);
			return 0;
		default:
			panic("usb_handle_msg: bogus message from USB");
	}
}


/*****************************************************************************
 *         usb_send_info                                                     *
 *****************************************************************************/
int
usb_send_info(long info_type, long info_value)
{
	int res = usb_send_dev_info(0, info_type, info_value);

	/* The old contract: anything but success is the HCD gone wrong. */
	if (res != 0 && res != ENODEV)
		panic("usb_send_info: got illegal response from HCD: %d", res);
	return res;
}

/*****************************************************************************
 *         usb_send_dev_info                                                 *
 *****************************************************************************/
/*
 * The message is cleared first.  It was not, and while it carried two
 * fields nobody read the rest; now that the HCD reads a third - which hub
 * the news is about - whatever was on the stack there would name a device.
 *
 * And the answer is returned rather than panicked on: news of a device
 * that the HCD then could not address is answered with an error, and the
 * hub driver resets the port and tries again, as Linux does (a device "not
 * accepting address" is retried with a fresh reset, PORT_INIT_TRIES).  An
 * HCD that knows nothing of this answers zero, as it always did.
 */
int
usb_send_dev_info(int dev_id, long info_type, long info_value)
{
	int res;
	message msg;

	if (hcd_ep == 0)
		return ENODEV;

	/* Prepare message */
	memset(&msg, 0, sizeof(msg));
	msg.m_type		= USB_RQ_SEND_INFO;
	msg.USB_INFO_TYPE	= info_type;
	msg.USB_INFO_VALUE	= info_value;
	msg.USB_INFO_DEV	= dev_id;

	/* Send/receive message */
	res = ipc_sendrec(hcd_ep, &msg);

	if (res == EDEADSRCDST)
		return ENODEV;

	if (res != 0)
		panic("usb_send_info: could not talk to HCD: %d", res);

	if (msg.m_type != USB_REPLY)
		panic("usb_send_info: got illegal response from HCD: %d", msg.m_type);

	return msg.USB_RESULT;
}
