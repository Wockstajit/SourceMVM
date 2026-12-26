use crate::advancedfx;

use std::ffi::c_char;
use core::ffi::CStr;

use boa_engine::{
    class::{
        Class,
        ClassBuilder,
    },
    property::Attribute,
    js_string,
    Context,
    Finalize,
    JsData,
    JsError,
    JsNativeError,
    JsResult,
    JsValue,
    js_value,
    NativeFunction,
    object::builtins::{
        JsFloat32Array,
        JsUint8Array
    },

    Trace
};

#[derive(Trace, Finalize, JsData)]
pub struct CVar {
    #[unsafe_ignore_trace]
    pub native: * mut advancedfx::cvar::CVar,
    #[unsafe_ignore_trace]
    cvar_type: advancedfx::cvar::CVarType,
}

impl CVar {
    #[must_use]
    pub fn new(native: * mut advancedfx::cvar::CVar) -> Self {        
        let cvar_type = advancedfx::cvar::afx_get_convar_type(native);
        Self {
            native: native,
            cvar_type: cvar_type,
        }
    }

    pub fn add_to_context(context: &mut Context) {
        context
            .register_global_class::<CVar>()
            .expect("the AdvancedfxCVar builtin shouldn't exist");        
    }

    fn error_typ_err(context: &Context) -> JsError {
        advancedfx::js::errors::make_error!(JsNativeError::typ(), "'this' is not a AdvancedfxCVar object", context).into()
    }

    fn get_index_from_name(_this: &JsValue, args: &[JsValue], context: &mut Context) -> JsResult<JsValue> {
        if 1 != args.len() { return Err(advancedfx::js::errors::error_arguments(context).into()) };

        let value = args[0].to_string(context).or_else(|_| Err(advancedfx::js::errors::error_arguments(context)))?;

        let Ok(c_string) = std::ffi::CString::new(value.to_std_string_escaped()) else {
            return Ok(JsValue::undefined());
        };
        let index = unsafe {advancedfx::cvar::afx_hook_source2_find_convar_index(c_string.as_ptr())};
        if usize::MAX == index {
            return Ok(JsValue::undefined());
        }

        Ok(js_value!(index as i32))
    }

    fn get_value_ex(this: &JsValue, context: &mut Context, get_mode: advancedfx::cvar::CVarGetMode) -> JsResult<JsValue> {
        let object = this.as_object().ok_or_else(|| Self::error_typ_err(context))?;
        let object_inner = object.downcast_ref::<CVar>().ok_or_else(|| Self::error_typ_err(context))?;

        let p_cvar = object_inner.native;
        let get_mode_i8 = get_mode as i8;
        let cvar_type = object_inner.cvar_type;

        match cvar_type {
            advancedfx::cvar::CVarType::Invalid => {
                return Err(advancedfx::js::errors::make_error!(JsNativeError::error(),"invalid cvar type", context).into());
            }
            advancedfx::cvar::CVarType::Bool => {
                let mut result : bool = false;
                if unsafe {advancedfx::cvar::afx_hook_source2_get_convar_bool(p_cvar,get_mode_i8,&mut result)} {
                    return Ok(js_value!(result));
                }
            }
            advancedfx::cvar::CVarType::Int16 => {
                let mut result : i32 = 0;
                if unsafe {advancedfx::cvar::afx_hook_source2_get_convar_int(p_cvar,get_mode_i8,&mut result)} {
                    return Ok(js_value!(result));
                }                        
            }
            advancedfx::cvar::CVarType::UInt16 => {
                let mut result : u32 = 0;
                if unsafe {advancedfx::cvar::afx_hook_source2_get_convar_uint(p_cvar,get_mode_i8,&mut result)} {
                    return Ok(js_value!(result as i32));
                }                        
            }
            advancedfx::cvar::CVarType::Int32 => {
                let mut result : i32 = 0;
                if unsafe {advancedfx::cvar::afx_hook_source2_get_convar_int(p_cvar,get_mode_i8,&mut result)} {
                    return Ok(js_value!(result));
                }                        
            }
            advancedfx::cvar::CVarType::UInt32 => {
                let mut result : u32 = 0;
                if unsafe {advancedfx::cvar::afx_hook_source2_get_convar_uint(p_cvar,get_mode_i8,&mut result)} {
                    return Ok(js_value!(result as i32));
                }                        
            }
            advancedfx::cvar::CVarType::Int64 => {
                let mut result : i64 = 0;
                if unsafe {advancedfx::cvar::afx_hook_source2_get_convar_int64(p_cvar,get_mode_i8,&mut result)} {
                    return Ok(js_value!(result));
                }                        
            }
            advancedfx::cvar::CVarType::UInt64 => {
                let mut result : u64 = 0;
                if unsafe {advancedfx::cvar::afx_hook_source2_get_convar_uint64(p_cvar,get_mode_i8,&mut result)} {
                    return Ok(js_value!(result));
                }                        
            }
            advancedfx::cvar::CVarType::Float32 => {
                let mut result : f64 = 0.0;
                if unsafe {advancedfx::cvar::afx_hook_source2_get_convar_double(p_cvar,get_mode_i8,&mut result)} {
                    return Ok(js_value!(result));
                }                      
            }
            advancedfx::cvar::CVarType::Float64 => {
                let mut result : f64 = 0.0;
                if unsafe {advancedfx::cvar::afx_hook_source2_get_convar_double(p_cvar,get_mode_i8,&mut result)} {
                    return Ok(js_value!(result));
                }                        
            }
            advancedfx::cvar::CVarType::String => {
                let mut result: *const c_char = std::ptr::null();
                if unsafe {advancedfx::cvar::afx_hook_source2_get_convar_string(p_cvar,get_mode_i8,&mut result)} {
                    if !result.is_null() {
                        let s = unsafe { CStr::from_ptr(result) }.to_string_lossy();
                        return Ok(js_value!(js_string!(&*s)));
                    }
                }                        
            }
            advancedfx::cvar::CVarType::Color => {
                let mut result = advancedfx::cvar::Color{r:0,g:0,b:0,a:0};
                if unsafe {advancedfx::cvar::afx_hook_source2_get_convar_color(p_cvar,get_mode_i8,&mut result)} {
                    let array = JsUint8Array::from_iter([result.r, result.g, result.b, result.a], context)?;
                    return Ok(js_value!(array));
                }                        
            }
            advancedfx::cvar::CVarType::Vector2 => {
                let mut result = advancedfx::cvar::Vector2{x:0.0,y:0.0};
                if unsafe {advancedfx::cvar::afx_hook_source2_get_convar_vec2(p_cvar,get_mode_i8,&mut result)} {
                    let array = JsFloat32Array::from_iter([result.x, result.y], context)?;
                    return Ok(js_value!(array));
                }                        
            }
            advancedfx::cvar::CVarType::Vector3 => {
                let mut result = advancedfx::cvar::Vector3{x:0.0,y:0.0,z:0.0};
                if unsafe {advancedfx::cvar::afx_hook_source2_get_convar_vec3(p_cvar,get_mode_i8,&mut result)} {
                    let array = JsFloat32Array::from_iter([result.x, result.y, result.z], context)?;
                    return Ok(js_value!(array));
                }                        
            }
            advancedfx::cvar::CVarType::Vector4 => {
                let mut result = advancedfx::cvar::Vector4{x:0.0,y:0.0,z:0.0,w:0.0};
                if unsafe {advancedfx::cvar::afx_hook_source2_get_convar_vec4(p_cvar,get_mode_i8,&mut result)} {
                    let array = JsFloat32Array::from_iter([result.x, result.y, result.z, result.w], context)?;
                    return Ok(js_value!(array));
                }                        
            }
            advancedfx::cvar::CVarType::Qangle => {
                let mut result = advancedfx::cvar::QAngle{x:0.0,y:0.0,z:0.0};
                if unsafe {advancedfx::cvar::afx_hook_source2_get_convar_qangle(p_cvar,get_mode_i8,&mut result)} {
                    let array = JsFloat32Array::from_iter([result.x, result.y, result.z], context)?;
                    return Ok(js_value!(array));
                }                        
            }
            advancedfx::cvar::CVarType::VectorWS => {
                let mut result = advancedfx::cvar::VectorWS{x:0.0,y:0.0,z:0.0};
                if unsafe {advancedfx::cvar::afx_hook_source2_get_convar_vecws(p_cvar,get_mode_i8,&mut result)} {
                    let array = JsFloat32Array::from_iter([result.x, result.y, result.z], context)?;
                    return Ok(js_value!(array));
                }                        
            }
        }

        Ok(JsValue::undefined())
    }

    fn set_value_error(context: &mut Context) -> JsError {
        return advancedfx::js::errors::make_error!(JsNativeError::error(),"could not set cvar value", context).into();
    }

    fn set_value_ex(this: &JsValue, args: &[JsValue], context: &mut Context, get_mode: advancedfx::cvar::CVarGetMode) -> JsResult<JsValue> {
        let object = this.as_object().ok_or_else(|| Self::error_typ_err(context))?;
        let object_inner = object.downcast_ref::<CVar>().ok_or_else(|| Self::error_typ_err(context))?;
        if 1 != args.len() { return Err(advancedfx::js::errors::error_arguments(context).into()) };

        let p_cvar = object_inner.native;
        let get_mode_i8 = get_mode as i8;
        let cvar_type = object_inner.cvar_type;

        let arg0 = &args[0];
        match cvar_type {
            advancedfx::cvar::CVarType::Invalid => {
                return Err(advancedfx::js::errors::make_error!(JsNativeError::error(),"invalid cvar type", context).into());
            }
            advancedfx::cvar::CVarType::Bool => {
               let value = arg0.to_boolean();
               if !unsafe{advancedfx::cvar::afx_hook_source2_set_convar_bool(p_cvar, get_mode_i8, value)} {
                   return Err(Self::set_value_error(context));
               }
               return Ok(JsValue::undefined());                                
            }
            advancedfx::cvar::CVarType::Int16 => {
                if let Ok(value) = arg0.to_int16(context) {
                    if !unsafe{advancedfx::cvar::afx_hook_source2_set_convar_int(p_cvar, get_mode_i8, value as i32)} {
                        return Err(Self::set_value_error(context));
                    }
                    return Ok(JsValue::undefined());                                
                }
            }
            advancedfx::cvar::CVarType::UInt16 => {
                if let Ok(value) = arg0.to_uint16(context) {
                    if !unsafe{advancedfx::cvar::afx_hook_source2_set_convar_uint(p_cvar, get_mode_i8, value as u32)} {
                        return Err(Self::set_value_error(context));
                    }
                    return Ok(JsValue::undefined());                                
                }
            }
            advancedfx::cvar::CVarType::Int32 => {
                if let Ok(value) = arg0.to_i32(context) {
                    if !unsafe{advancedfx::cvar::afx_hook_source2_set_convar_int(p_cvar, get_mode_i8, value)} {
                        return Err(Self::set_value_error(context));
                    }
                    return Ok(JsValue::undefined());                                
                }
            }
            advancedfx::cvar::CVarType::UInt32 => {
                if let Ok(value) = arg0.to_u32(context) {
                    if !unsafe{advancedfx::cvar::afx_hook_source2_set_convar_uint(p_cvar, get_mode_i8, value)} {
                        return Err(Self::set_value_error(context));
                    }
                    return Ok(JsValue::undefined());                                
                }
            }
            advancedfx::cvar::CVarType::Int64 => {
                if let Ok(value) = arg0.to_big_int64(context) {
                    if !unsafe{advancedfx::cvar::afx_hook_source2_set_convar_int64(p_cvar, get_mode_i8, value)} {
                        return Err(Self::set_value_error(context));
                    }
                    return Ok(JsValue::undefined());                                
                }
            }
            advancedfx::cvar::CVarType::UInt64 => {
                if let Ok(value) = arg0.to_big_uint64(context) {
                    if !unsafe{advancedfx::cvar::afx_hook_source2_set_convar_uint64(p_cvar, get_mode_i8, value)} {
                        return Err(Self::set_value_error(context));
                    }
                    return Ok(JsValue::undefined());                                
                }                       
            }
            advancedfx::cvar::CVarType::Float32 => {
                if let Ok(value) = arg0.to_f32(context) {
                    if !unsafe{advancedfx::cvar::afx_hook_source2_set_convar_double(p_cvar, get_mode_i8, value as f64)} {
                        return Err(Self::set_value_error(context));
                    }
                    return Ok(JsValue::undefined());                                
                }                        
            }
            advancedfx::cvar::CVarType::Float64 => {
                if let Ok(value) = arg0.to_number(context) {
                    if !unsafe{advancedfx::cvar::afx_hook_source2_set_convar_double(p_cvar, get_mode_i8, value)} {
                        return Err(Self::set_value_error(context));
                    }
                    return Ok(JsValue::undefined());                                
                }                         
            }
            advancedfx::cvar::CVarType::String => {
                if let Ok(value) = arg0.to_string(context) {
                    let Ok(c_string) = std::ffi::CString::new(value.to_std_string_escaped()) else {
                        return Err(advancedfx::js::errors::error_arguments(context).into());
                    };
                    if !unsafe {advancedfx::cvar::afx_hook_source2_set_convar_string(p_cvar,get_mode_i8, c_string.as_ptr())} {
                        return Err(Self::set_value_error(context));
                    }
                    return Ok(JsValue::undefined());
                }                                   
            }
            advancedfx::cvar::CVarType::Color => {
                if let Some(value) = arg0.as_object() {
                    if let Ok(array) = JsUint8Array::from_object(value.clone()) {
                        let vals = {
                            let mut iter = array.iter(context);
                            (iter.next(), iter.next(), iter.next(), iter.next(), iter.next())
                        };
                        if let (Some(r), Some(g), Some(b), Some(a), None) = vals {
                            let value = advancedfx::cvar::Color{r,g,b,a};
                            if !unsafe{advancedfx::cvar::afx_hook_source2_set_convar_color(p_cvar, get_mode_i8, &value)} {
                                return Err(Self::set_value_error(context));
                            }
                            return Ok(JsValue::undefined());
                        }
                    }
                }
            }
            advancedfx::cvar::CVarType::Vector2 => {
                if let Some(value) = arg0.as_object() {
                    if let Ok(array) = JsFloat32Array::from_object(value.clone()) {
                        let vals = {
                            let mut iter = array.iter(context);
                            (iter.next(), iter.next(), iter.next())
                        };
                        if let (Some(x), Some(y), None) = vals {
                            let value = advancedfx::cvar::Vector2{x,y};
                            if !unsafe{advancedfx::cvar::afx_hook_source2_set_convar_vec2(p_cvar, get_mode_i8, &value)} {
                                return Err(Self::set_value_error(context));
                            }
                            return Ok(JsValue::undefined());
                        }
                    }                                
                }
            }
            advancedfx::cvar::CVarType::Vector3 => {
                if let Some(value) = arg0.as_object() {
                    if let Ok(array) = JsFloat32Array::from_object(value.clone()) {
                        let vals = {
                            let mut iter = array.iter(context);
                            (iter.next(), iter.next(), iter.next(), iter.next())
                        };
                        if let (Some(x), Some(y), Some(z), None) = vals {
                            let value = advancedfx::cvar::Vector3{x,y,z};
                            if !unsafe{advancedfx::cvar::afx_hook_source2_set_convar_vec3(p_cvar, get_mode_i8, &value)} {
                                return Err(Self::set_value_error(context));
                            }
                            return Ok(JsValue::undefined());
                        }
                    } 
                }
            }
            advancedfx::cvar::CVarType::Vector4 => {
                if let Some(value) = arg0.as_object() {
                    if let Ok(array) = JsFloat32Array::from_object(value.clone()) {
                        let vals = {
                            let mut iter = array.iter(context);
                            (iter.next(), iter.next(), iter.next(), iter.next(), iter.next())
                        };
                        if let (Some(x), Some(y), Some(z), Some(w), None) = vals {
                            let value = advancedfx::cvar::Vector4{x,y,z,w};
                            if !unsafe{advancedfx::cvar::afx_hook_source2_set_convar_vec4(p_cvar, get_mode_i8, &value)} {
                                return Err(Self::set_value_error(context));
                            }
                            return Ok(JsValue::undefined());
                        }
                    } 
                }
            }
            advancedfx::cvar::CVarType::Qangle => {
                if let Some(value) = arg0.as_object() {
                    if let Ok(array) = JsFloat32Array::from_object(value.clone()) {
                        let vals = {
                            let mut iter = array.iter(context);
                            (iter.next(), iter.next(), iter.next(), iter.next())
                        };
                        if let (Some(x), Some(y), Some(z), None) = vals {
                            let value = advancedfx::cvar::QAngle{x,y,z};
                            if !unsafe{advancedfx::cvar::afx_hook_source2_set_convar_qangle(p_cvar, get_mode_i8, &value)} {
                                return Err(Self::set_value_error(context));
                            }
                            return Ok(JsValue::undefined());
                        }
                    }    
                }
            }
            advancedfx::cvar::CVarType::VectorWS => {
                if let Some(value) = arg0.as_object() {
                    if let Ok(array) = JsFloat32Array::from_object(value.clone()) {
                        let vals = {
                            let mut iter = array.iter(context);
                            (iter.next(), iter.next(), iter.next(), iter.next())
                        };
                        if let (Some(x), Some(y), Some(z), None) = vals {
                            let value = advancedfx::cvar::VectorWS{x,y,z};
                            if !unsafe{advancedfx::cvar::afx_hook_source2_set_convar_vecws(p_cvar, get_mode_i8, &value)} {
                                return Err(Self::set_value_error(context));
                            }
                            return Ok(JsValue::undefined());
                        }
                    } 
                }
            }
        }

        Ok(JsValue::undefined())
    }

    fn get_value(this: &JsValue, _args: &[JsValue], context: &mut Context) -> JsResult<JsValue> {
        return Self::get_value_ex(this, context, advancedfx::cvar::CVarGetMode::Value);
    }   
    fn get_default_value(this: &JsValue, _args: &[JsValue], context: &mut Context) -> JsResult<JsValue> {
        return Self::get_value_ex(this, context, advancedfx::cvar::CVarGetMode::DefaultValue);
    }   
    fn get_min_value(this: &JsValue, _args: &[JsValue], context: &mut Context) -> JsResult<JsValue> {
        return Self::get_value_ex(this, context, advancedfx::cvar::CVarGetMode::MinValue);
    }   
    fn get_max_value(this: &JsValue, _args: &[JsValue], context: &mut Context) -> JsResult<JsValue> {
        return Self::get_value_ex(this, context, advancedfx::cvar::CVarGetMode::MaxValue);
    } 

    fn set_value(this: &JsValue, args: &[JsValue], context: &mut Context) -> JsResult<JsValue> {
        return Self::set_value_ex(this, args, context, advancedfx::cvar::CVarGetMode::Value);
    }   

    fn get_type(this: &JsValue, _args: &[JsValue], context: &mut Context) -> JsResult<JsValue> {
        let object = this.as_object().ok_or_else(|| Self::error_typ_err(context))?;
        let object_inner = object.downcast_ref::<CVar>().ok_or_else(|| Self::error_typ_err(context))?;

        Ok(js_value!(object_inner.cvar_type as i32))
    }

    fn get_name(this: &JsValue, _args: &[JsValue], context: &mut Context) -> JsResult<JsValue> {
        let object = this.as_object().ok_or_else(|| Self::error_typ_err(context))?;
        let object_inner = object.downcast_ref::<CVar>().ok_or_else(|| Self::error_typ_err(context))?;

        let p_cvar = object_inner.native;
        let mut result: *const c_char = std::ptr::null();
        if unsafe {advancedfx::cvar::afx_hook_source2_get_convar_name(p_cvar,&mut result)} {
            if !result.is_null() {
                let s = unsafe { CStr::from_ptr(result) }.to_string_lossy();
                return Ok(js_value!(js_string!(&*s)));
            }
        }

        Ok(JsValue::undefined()) // This probably will never happen, just here in case.
    }
    fn get_help_string(this: &JsValue, _args: &[JsValue], context: &mut Context) -> JsResult<JsValue> {
        let object = this.as_object().ok_or_else(|| Self::error_typ_err(context))?;
        let object_inner = object.downcast_ref::<CVar>().ok_or_else(|| Self::error_typ_err(context))?;

        let p_cvar = object_inner.native;
        let mut result: *const c_char = std::ptr::null();
        if unsafe {advancedfx::cvar::afx_hook_source2_get_convar_help_string(p_cvar,&mut result)} {
            if !result.is_null() {
                let s = unsafe { CStr::from_ptr(result) }.to_string_lossy();
                return Ok(js_value!(js_string!(&*s)));
            }
        }

        Ok(JsValue::undefined())
    }
}

impl Class for CVar {
    const NAME: &'static str = "AdvancedfxCVar";
    const LENGTH: usize = 3;

    fn data_constructor(
        _this: &JsValue,
        args: &[JsValue],
        context: &mut Context,
    ) -> JsResult<Self> {
        if 1 != args.len() { return Err(advancedfx::js::errors::error_arguments(context).into()) };

        let index = args[0].to_i32(context).or_else(|_| Err(advancedfx::js::errors::error_arguments(context)))?;

        let cvar = unsafe { advancedfx::cvar::afx_hook_source2_get_convar(index as usize) };
        if cvar.is_null() {
            return Err(advancedfx::js::errors::make_error!(JsNativeError::error(),"not a valid cvar", context).into());
        }

        Ok(CVar::new(cvar))
    }

    fn init(class: &mut ClassBuilder<'_>) -> JsResult<()> {
        let realm = class.context().realm().clone();
        class
            .static_method(
                js_string!("getIndexFromName"),
                1,
                NativeFunction::from_fn_ptr(CVar::get_index_from_name),
            )        
            .accessor(
                js_string!("name"),
                Some(NativeFunction::from_fn_ptr(CVar::get_name).to_js_function(&realm)),
                None,
                Attribute::all()
            )
            .accessor(
                js_string!("helpString"),
                Some(NativeFunction::from_fn_ptr(CVar::get_help_string).to_js_function(&realm)),
                None,
                Attribute::all()
            )
            .accessor(
                js_string!("value"),
                Some(NativeFunction::from_fn_ptr(CVar::get_value).to_js_function(&realm)),
                Some(NativeFunction::from_fn_ptr(CVar::set_value).to_js_function(&realm)),
                Attribute::all()
            )
            .accessor(
                js_string!("defaultValue"),
                Some(NativeFunction::from_fn_ptr(CVar::get_default_value).to_js_function(&realm)),
                None,
                Attribute::all()
            )
            .accessor(
                js_string!("minValue"),
                Some(NativeFunction::from_fn_ptr(CVar::get_min_value).to_js_function(&realm)),
                None,
                Attribute::all()
            )
            .accessor(
                js_string!("maxValue"),
                Some(NativeFunction::from_fn_ptr(CVar::get_max_value).to_js_function(&realm)),
                None,
                Attribute::all()
            )
            .method(
                js_string!("getType"),
                1,
                NativeFunction::from_fn_ptr(CVar::get_type),
            )
        ;
        Ok(())
    }
}


