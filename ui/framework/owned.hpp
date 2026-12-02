// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <lvgl.h>
#include <memory>
#include <new>
#include <utility>
namespace ui_framework {
template<class T>struct ViewDelete {
    void operator()(T* value)const{if(value){value->~T();lv_free(value);}}
};
template<class T>using ViewPtr=std::unique_ptr<T,ViewDelete<T>>;
template<class T,class... Args>ViewPtr<T> make_view(Args&&... args){
    void* memory=lv_malloc(sizeof(T));if(!memory)throw std::bad_alloc();
    try{return ViewPtr<T>(new(memory)T(std::forward<Args>(args)...));}
    catch(...){lv_free(memory);throw;}
}
}
