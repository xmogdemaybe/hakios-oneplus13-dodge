/*
 * FIFO asynchronous command-buffer completion thread for HakiosMetal.
 *
 * Included from metal_driver.m after @implementation HakiosMetalCommandBuffer.
 * Keeps rw_pipe_lock out of fence waits and delivers handlers off the
 * completion thread so callers never deadlock on later command buffers.
 */

struct rw_completion_item {
	struct rw_completion_item *next;
	HakiosMetalCommandBuffer *buffer;   /* retained until completion finishes */
	struct rwa_device *device;
	struct rwa_fence *fence;            /* NULL: already finished or error */
};

static pthread_mutex_t rw_completion_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t rw_completion_more = PTHREAD_COND_INITIALIZER;
static pthread_cond_t rw_completion_done = PTHREAD_COND_INITIALIZER;
static struct rw_completion_item *rw_completion_head;
static struct rw_completion_item **rw_completion_tail = &rw_completion_head;
static pthread_t rw_completion_tid;
static BOOL rw_completion_started;

static dispatch_queue_t
rw_handler_queue(void)
{
	static dispatch_queue_t queue;
	static dispatch_once_t once;

	dispatch_once(&once, ^{
		dispatch_queue_attr_t attr = dispatch_queue_attr_make_with_qos_class(
		    DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0);
		queue = dispatch_queue_create("hakios.metal.handlers", attr);
	});
	return queue;
}

static void *rw_completion_main(void *unused);

static BOOL
rw_completion_ensure_thread(void)
{
	static dispatch_once_t once;

	dispatch_once(&once, ^{
		pthread_t thread;
		if (pthread_create(&thread, NULL, rw_completion_main, NULL) == 0) {
			pthread_detach(thread);
			rw_completion_started = YES;
		}
	});
	return rw_completion_started;
}

@implementation HakiosMetalCommandBuffer (AsyncCompletion)

- (void)hakiosDeliverHandlersAsync:(NSArray *)handlers
{
	dispatch_queue_t queue;

	if ([handlers count] == 0) {
		return;
	}
	queue = [_queue hakiosCompletionQueue];
	dispatch_async(queue != nil ? queue : rw_handler_queue(), ^{
		for (id handler in handlers) {
			((void (^)(id))handler)(self);
		}
	});
}

- (void)hakiosSignalEvents:(NSArray *)signals
{
	for (NSArray *pair in signals) {
		id event = pair[0];
		uint64_t value = [pair[1] unsignedLongLongValue];

		if ([event respondsToSelector:@selector(setSignaledValue:)] &&
		    (![event respondsToSelector:@selector(signaledValue)] ||
		     [(id<MTLSharedEvent>)event signaledValue] < value)) {
			[(id<MTLSharedEvent>)event setSignaledValue:value];
		}
	}
}

- (void)hakiosCompleteWithFence:(struct rwa_fence *)fence device:(struct rwa_device *)device
{
	BOOL wait_failed = NO;
	NSArray *signals = nil;
	NSArray *completed = nil;

	/* Fence wait runs strictly outside rw_pipe_lock and rw_completion_lock. */
	if (fence != NULL && mesa.fence_wait != NULL) {
		uint64_t tw0 = rw_prof_on() ? rw_now_ns() : 0;
		int rc = mesa.fence_wait(device, fence);
		if (tw0) {
			rw_prof.wait_ns += rw_now_ns() - tw0;
		}
		if (rc != 0) {
			static uint32_t said;
			uint32_t n = __atomic_fetch_add(&said, 1, __ATOMIC_RELAXED);
			if (n < 16 || (n & 63u) == 0) {
				rw_print("THE GPU DID NOT FINISH: async fence wait timed out (%u total)\n", n + 1);
			}
			wait_failed = YES;
		}
		/* Release fence under rw_pipe_lock (microsecond ref-drop). */
		rw_pipe_enter();
		if (mesa.fence_release != NULL) {
			mesa.fence_release(device, fence);
		}
		rw_pipe_leave();
	}

	if (wait_failed) {
		pthread_mutex_lock(&rw_completion_lock);
		if (_error == nil) {
			_error = [[NSError errorWithDomain:@"HakiosMetal" code:3
			                          userInfo:@{ NSLocalizedDescriptionKey:
			                                      @"the GPU did not finish this command buffer in time" }] retain];
		}
		__atomic_store_n(&_status, RW_CB_ERROR, __ATOMIC_RELEASE);
		pthread_mutex_unlock(&rw_completion_lock);
	}

	NSUInteger cur_status = __atomic_load_n(&_status, __ATOMIC_ACQUIRE);
	if (!wait_failed && cur_status != RW_CB_ERROR) {
		pthread_mutex_lock(&rw_completion_lock);
		signals = _signals;
		_signals = nil;
		pthread_mutex_unlock(&rw_completion_lock);
		if ([signals count] > 0) {
			[self hakiosSignalEvents:signals];
		}
		[signals release];
	}

	pthread_mutex_lock(&rw_completion_lock);
	if (!wait_failed && __atomic_load_n(&_status, __ATOMIC_ACQUIRE) != RW_CB_ERROR) {
		__atomic_store_n(&_status, RW_CB_COMPLETED, __ATOMIC_RELEASE);
	}
	completed = _completed;
	_completed = nil;
	__atomic_store_n(&_phase, RW_CB_PHASE_FINISHED, __ATOMIC_RELEASE);
	pthread_cond_broadcast(&rw_completion_done);
	pthread_mutex_unlock(&rw_completion_lock);

	[self hakiosDeliverHandlersAsync:completed];
	[completed release];
}

- (void)hakiosCompleteLaterWithFence:(struct rwa_fence *)fence device:(struct rwa_device *)device
{
	struct rw_completion_item *item = calloc(1, sizeof(*item));
	NSArray *scheduled;
	BOOL ready = rw_completion_ensure_thread();

	pthread_mutex_lock(&rw_completion_lock);
	if (__atomic_load_n(&_status, __ATOMIC_ACQUIRE) < RW_CB_SCHEDULED) {
		__atomic_store_n(&_status, RW_CB_SCHEDULED, __ATOMIC_RELEASE);
	}
	scheduled = _scheduled;
	_scheduled = nil;
	__atomic_store_n(&_phase, RW_CB_PHASE_SCHEDULED, __ATOMIC_RELEASE);
	pthread_mutex_unlock(&rw_completion_lock);

	[self hakiosDeliverHandlersAsync:scheduled];
	[scheduled release];

	if (item == NULL || !ready) {
		HakiosMetalCommandBuffer *buf = [self retain];
		free(item);
		rw_print("cannot queue a command buffer for async completion; completing inline\n");
		[buf hakiosCompleteWithFence:fence device:device];
		[buf release];
		return;
	}
	item->buffer = [self retain];
	item->device = device;
	item->fence = fence;
	pthread_mutex_lock(&rw_completion_lock);
	*rw_completion_tail = item;
	rw_completion_tail = &item->next;
	pthread_cond_signal(&rw_completion_more);
	pthread_mutex_unlock(&rw_completion_lock);
}

- (void)hakiosAddScheduled:(void (^)(id))handler
{
	pthread_mutex_lock(&rw_completion_lock);
	if (__atomic_load_n(&_phase, __ATOMIC_ACQUIRE) < RW_CB_PHASE_SCHEDULED) {
		if (_scheduled == nil) {
			_scheduled = [[NSMutableArray alloc] init];
		}
		[_scheduled addObject:[[handler copy] autorelease]];
		handler = nil;
	}
	pthread_mutex_unlock(&rw_completion_lock);
	if (handler != nil) {
		[self hakiosDeliverHandlersAsync:@[ [[handler copy] autorelease] ]];
	}
}

- (void)hakiosAddCompleted:(void (^)(id))handler
{
	pthread_mutex_lock(&rw_completion_lock);
	if (__atomic_load_n(&_phase, __ATOMIC_ACQUIRE) < RW_CB_PHASE_FINISHED) {
		if (_completed == nil) {
			_completed = [[NSMutableArray alloc] init];
		}
		[_completed addObject:[[handler copy] autorelease]];
		handler = nil;
	}
	pthread_mutex_unlock(&rw_completion_lock);
	if (handler != nil) {
		[self hakiosDeliverHandlersAsync:@[ [[handler copy] autorelease] ]];
	}
}

- (BOOL)hakiosAwaitCompletion
{
	if (pthread_equal(pthread_self(), rw_completion_tid)) {
		return YES;
	}
	pthread_mutex_lock(&rw_completion_lock);
	if (__atomic_load_n(&_phase, __ATOMIC_ACQUIRE) < RW_CB_PHASE_COMMITTED) {
		pthread_mutex_unlock(&rw_completion_lock);
		return NO;
	}
	while (__atomic_load_n(&_phase, __ATOMIC_ACQUIRE) < RW_CB_PHASE_FINISHED) {
		pthread_cond_wait(&rw_completion_done, &rw_completion_lock);
	}
	pthread_mutex_unlock(&rw_completion_lock);
	return YES;
}

@end

static void *
rw_completion_main(void *unused)
{
	(void)unused;
	pthread_setname_np("hakios.metal.completion");
	pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
	rw_completion_tid = pthread_self();
	for (;;) {
		struct rw_completion_item *item;

		pthread_mutex_lock(&rw_completion_lock);
		while (rw_completion_head == NULL) {
			pthread_cond_wait(&rw_completion_more, &rw_completion_lock);
		}
		item = rw_completion_head;
		pthread_mutex_unlock(&rw_completion_lock);

		@autoreleasepool {
			[item->buffer hakiosCompleteWithFence:item->fence device:item->device];
		}

		pthread_mutex_lock(&rw_completion_lock);
		rw_completion_head = item->next;
		if (rw_completion_head == NULL) {
			rw_completion_tail = &rw_completion_head;
		}
		pthread_mutex_unlock(&rw_completion_lock);

		[item->buffer release];
		free(item);
	}
	return NULL;
}
