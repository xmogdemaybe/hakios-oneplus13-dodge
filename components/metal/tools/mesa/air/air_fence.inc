/*
 * Unlocked fence exports for asynchronous command-buffer completion.
 *
 * Included from air_metal.c so it shares struct rwa_device, rwa_fb_unbind()
 * and RWA_FENCE_TIMEOUT_NS without pulling Gallium headers into air_metal.h.
 */

struct rwa_fence *
rwa_flush_fence(struct rwa_device *device)
{
   struct pipe_fence_handle *fence = NULL;

   if (!device || !device->pipe)
      return NULL;
   rwa_fb_unbind(device);
   device->pipe->flush(device->pipe, &fence, 0);
   return (struct rwa_fence *)fence;
}

int
rwa_fence_wait(struct rwa_device *device, struct rwa_fence *fence)
{
   if (!device || !device->screen || !fence)
      return 0;
   /* ctx = NULL: safe to sleep outside rw_pipe_lock (no pipe_context access). */
   bool done = device->screen->fence_finish(device->screen, NULL,
                                            (struct pipe_fence_handle *)fence,
                                            RWA_FENCE_TIMEOUT_NS);
   return done ? 0 : -1;
}

void
rwa_fence_release(struct rwa_device *device, struct rwa_fence *fence)
{
   struct pipe_fence_handle *pf = (struct pipe_fence_handle *)fence;

   if (!device || !device->screen || !pf)
      return;
   device->screen->fence_reference(device->screen, &pf, NULL);
}
