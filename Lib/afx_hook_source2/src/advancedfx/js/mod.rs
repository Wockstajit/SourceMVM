pub mod campath;
pub mod cvar;
pub mod errors;
pub mod events;
pub mod fs;
pub mod math;

use std::rc::Rc;
use std::rc::Weak;

use boa_engine::Context;
use boa_engine::Finalize;
use boa_engine::JsData;
use boa_engine::Trace;

pub struct BoxedContext {
    ptr: *mut Context
}

impl Drop for BoxedContext {
    fn drop(&mut self) {
        if !self.ptr.is_null() {
            let ptr = self.ptr;
            self.ptr = std::ptr::null_mut();
            unsafe {
                drop(Box::from_raw(ptr));
            }
            boa_gc::force_collect();
            boa_gc::force_collect();
        }
    }
}

impl BoxedContext {
    pub fn new(context: Context) -> Self {
        Self {
            ptr: Box::into_raw(Box::new(context))
        }
    }

    pub fn get(&self) -> &mut Context {
        unsafe {&mut *self.ptr}
    }
}

#[derive(Trace, Finalize, JsData)]
pub struct ContextRef {
    #[unsafe_ignore_trace]
    context: Weak<BoxedContext>
}

impl ContextRef {
    pub fn add_to_context(context:  Rc<BoxedContext>) {
        let context_ref = ContextRef {
            context: Rc::downgrade(&context)
        };

        context.get().insert_data(context_ref);
    }

    pub fn get_from_context_weak(context: &Context) -> Weak::<BoxedContext> {
        context
            .get_data::<ContextRef>()
            .map(|r| r.context.clone())
            .unwrap_or_default()
    }
}
