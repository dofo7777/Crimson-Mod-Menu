#include "crimson_mod_menu.hpp"
#include "test_api_access.h"
#include "mod_discovery/cmm_registry.h"
#include "mod_discovery/cmm_numeric_step.h"
#include "overlay/ui/cmm_ui_controller.h"
#include "overlay/ui/cmm_ui_model.h"
#include "api/cmm_api_guard.h"
#include <new>
#include <stdexcept>
#include <cmath>
#include <cstdio>

namespace cmm::ui {
struct BindingStepTestAccess {
    static void Drag(UiController& controller, DisplayRow& row, float x) { controller.SetSliderFromMouseX(row,x); }
};
}

// 真实注册、延迟加载、刷新和控件输入路径验证过滤策略与数值步进。
// Exercise registration, lazy loading, refresh and control input paths for binding policies and numeric steps.
int TestBindingFiltersAndNumericSteps() {
    using namespace cmm;
    using namespace cmm::ui;
#define STEP_CHECK(x) do { if (!(x)) { std::fprintf(stderr,"Binding/step check failed at %d: %s\n",__LINE__,#x); return 1; } } while (false)
    auto& registry=ModRegistry::Instance();
    registry.Clear();
    CrimsonModRegistration registration{};
    registration.abi_version=CRIMSON_MOD_SETTINGS_ABI_VERSION;
    registration.struct_size = sizeof(registration);
    registration.mod_id="binding_step_test";
    registration.fallback_name="Binding Step";
    registration.get_tabs=[](const char*,CrimsonModTabList* out,void*) -> int {
        static CrimsonModTabDescriptor tabs[]={{"settings","Settings"}};
        out->tabs=tabs;out->tab_count=1;return 1;
    };
    registration.get_tab_content=[](const char*,const char*,CrimsonModTabContent* out,void*) -> int {
        static CrimsonModSettingItem items[5];
        items[0]=crimson::Keybind("key","Key","F1");
        items[1]=crimson::GamepadBind("pad","Pad","A");
        items[2]=crimson::Slider("tiny","Tiny",.00001f,0,.001f,.00001f);
        items[3]=crimson::Slider("offset","Offset",-1.1f,-2,1,.3f);
        items[4]=crimson::Slider("range","Range",0,0,.001f,.00001f);
        items[4].control_type=CRIMSON_CONTROL_RANGE_SLIDER;
        items[4].current_value=items[4].default_value=crimson::Value("0.00001,0.0009");
        static CrimsonModSection section{"controls","Controls",items,5};
        out->sections=&section;out->section_count=1;return 1;
    };
    STEP_CHECK(TestApi().register_mod(&registration));
    uint32_t allowed[]={VK_F1,VK_F2},denied[]={VK_F2};
    CrimsonBindingFilter filter{sizeof(filter),CRIMSON_BIND_FUNCTION,allowed,2,denied,1};
    STEP_CHECK(TestApi().set_binding_filter(registration.mod_id,"","key",&filter));
    allowed[0]='A';denied[0]=VK_F1;
    registry.EnsureModTabsLoaded(0,"eng");
    registry.EnsureTabContentLoaded(0,0,"eng");
    STEP_CHECK(registry.SetItemTextValue(0,0,0,0,"F1"));
    STEP_CHECK(!registry.SetItemTextValue(0,0,0,0,"F2"));
    STEP_CHECK(!registry.SetItemTextValue(0,0,0,0,"F3"));
    STEP_CHECK(!registry.SetItemTextValue(0,0,0,0,"A"));
    STEP_CHECK(!registry.SetItemTextValue(0,0,0,0,"MouseLeft"));
    STEP_CHECK(registry.RefreshTab(registration.mod_id,"settings"));
    registry.EnsureTabContentLoaded(0,0,"eng");
    STEP_CHECK(registry.GetBindingFilter(registration.mod_id,"settings","key").Allows(false,VK_F1));
    STEP_CHECK(!registry.GetBindingFilter(registration.mod_id,"settings","key").Allows(false,VK_F2));
    CrimsonBindingFilter mouse{sizeof(mouse),CRIMSON_BIND_MOUSE};
    STEP_CHECK(TestApi().set_binding_filter(registration.mod_id,"settings","key",&mouse));
    STEP_CHECK(registry.SetItemTextValue(0,0,0,0,"MouseLeft"));
    STEP_CHECK(!registry.SetItemTextValue(0,0,0,0,"F1"));
    STEP_CHECK(TestApi().set_binding_filter(registration.mod_id,"settings","key",nullptr));
    STEP_CHECK(!registry.SetItemTextValue(0,0,0,0,"MouseLeft"));
    STEP_CHECK(TestApi().set_binding_filter(registration.mod_id,"","key",nullptr));
    STEP_CHECK(registry.SetItemTextValue(0,0,0,0,"A"));
    STEP_CHECK(!registry.SetItemTextValue(0,0,0,0,"MouseLeft"));
    STEP_CHECK(registry.SetItemTextValue(0,0,0,0,""));
    mouse.struct_size=0;
    STEP_CHECK(!TestApi().set_binding_filter(registration.mod_id,"settings","key",&mouse));
    filter={sizeof(filter),CRIMSON_BIND_ALL,nullptr,1};
    STEP_CHECK(!TestApi().set_binding_filter(registration.mod_id,"settings","key",&filter));
    STEP_CHECK(!TestApi().set_binding_filter(registration.mod_id,"settings\nkey","key",nullptr));

    uint32_t padAllow[]={XINPUT_GAMEPAD_A,XINPUT_GAMEPAD_B},padDeny[]={XINPUT_GAMEPAD_B};
    filter={sizeof(filter),CRIMSON_BIND_GAMEPAD,padAllow,2,padDeny,1};
    STEP_CHECK(TestApi().set_binding_filter(registration.mod_id,"settings","pad",&filter));
    OwnedSettingValue value;value.type=CRIMSON_VALUE_STRING;value.str_val="A";
    STEP_CHECK(registry.ApplySettingChange(registration.mod_id,"settings","pad",value));
    value.str_val="A,B";
    STEP_CHECK(!registry.ApplySettingChange(registration.mod_id,"settings","pad",value));
    STEP_CHECK(!registry.SetItemTextValue(0,0,0,1,value.str_val));
    value.str_val="Ctrl+A";
    STEP_CHECK(!registry.ApplySettingChange(registration.mod_id,"settings","pad",value));
    value.str_val="MouseLeft";
    STEP_CHECK(!registry.ApplySettingChange(registration.mod_id,"settings","key",value));

    const auto approximately=[](float a,float b){return std::fabs(a-b)<1e-7f;};
    STEP_CHECK(approximately(SnapNumericStep(-1.54f,-2,1,.3f),-1.4f));
    STEP_CHECK(approximately(AdvanceNumericStep(-1.54f,-2,1,.3f,1),-1.4f));
    STEP_CHECK(approximately(AdvanceNumericStep(-1.54f,-2,1,.3f,-1),-1.7f));
    STEP_CHECK(approximately(SnapNumericStep(1,0,1,.3f),1));
    STEP_CHECK(approximately(AdvanceNumericStep(1,0,1,.3f,-1),.9f));
    STEP_CHECK(approximately(AdvanceNumericStep(.9f,0,1,.3f,1),1));
    STEP_CHECK(AdvanceNumericStep(.5f,0,1,.00001f,-1)<.5f);
    STEP_CHECK(AdvanceNumericStep(.5f,0,1,.00001f,1)>.5f);
    STEP_CHECK(registry.InteractWithItem(0,0,0,2,1,&value));
    STEP_CHECK(approximately(value.float_val,.00002f));
    value.type=CRIMSON_VALUE_FLOAT;value.float_val=-1.54f;
    STEP_CHECK(registry.ApplySettingChange(registration.mod_id,"settings","offset",value));
    STEP_CHECK(registry.InteractWithItem(0,0,0,3,-1,&value));
    STEP_CHECK(approximately(value.float_val,-1.7f));
    float low=0,high=0;
    STEP_CHECK(crimson::ParseRangeValue(crimson::FormatRangeValue(.00001f,.00003f),low,high));
    STEP_CHECK(low==.00001f && high==.00003f);

    UiController controller;
    auto& model=controller.TestModel();
    model.tabs.resize(1);model.tabs[0].tab_key="settings";
    DisplayRow row;row.mod_id=registration.mod_id;row.item_index=2;row.kind=RowKind::Slider;
    row.sliderTrackBounds={0,0,1000,10};
    row.item=registry.GetModsSnapshot()[0].tabs[0].sections[0].items[2];
    BindingStepTestAccess::Drag(controller,row,24);
    STEP_CHECK(approximately(registry.GetModsSnapshot()[0].tabs[0].sections[0].items[2].current_value.float_val,.00002f));
    BindingStepTestAccess::Drag(controller,row,1000);
    STEP_CHECK(approximately(registry.GetModsSnapshot()[0].tabs[0].sections[0].items[2].current_value.float_val,.001f));
    row.item_index=4;row.kind=RowKind::RangeSlider;
    row.item=registry.GetModsSnapshot()[0].tabs[0].sections[0].items[4];
    model.draggedRangeThumb=0;
    BindingStepTestAccess::Drag(controller,row,36);
    STEP_CHECK(crimson::ParseRangeValue(registry.GetModsSnapshot()[0].tabs[0].sections[0].items[4].current_value.str_val,low,high));
    STEP_CHECK(approximately(low,.00004f) && approximately(high,.0009f));
    row.item=registry.GetModsSnapshot()[0].tabs[0].sections[0].items[4];
    model.draggedRangeThumb=1;
    BindingStepTestAccess::Drag(controller,row,876);
    STEP_CHECK(crimson::ParseRangeValue(registry.GetModsSnapshot()[0].tabs[0].sections[0].items[4].current_value.str_val,low,high));
    STEP_CHECK(approximately(low,.00004f) && approximately(high,.00088f));
    STEP_CHECK(TestApi().unregister_mod(registration.mod_id));
    STEP_CHECK(TestApi().register_mod(&registration));
    STEP_CHECK(registry.GetBindingFilter(registration.mod_id,"settings","pad").Allows(true,XINPUT_GAMEPAD_B));
    registry.Clear();
    std::puts("[PASS] TestBindingFiltersAndNumericSteps");
    return 0;
#undef STEP_CHECK
}

// 浮点滑条收到 INT 初始值时须统一为 FLOAT，格式化与拖动编辑都按 is_integer 工作；API 屏障吞掉异常并返回失败值。
// A float slider given an INT initial value is coerced to FLOAT so formatting and drag edits follow is_integer; the API barrier swallows exceptions and returns the failure value.
int TestNumericValueCoercionAndApiGuard() {
    using namespace cmm;
    using namespace cmm::ui;
#define COERCE_CHECK(x) do { if (!(x)) { std::fprintf(stderr,"Numeric coercion check failed at %d: %s\n",__LINE__,#x); return 1; } } while (false)
    auto& registry=ModRegistry::Instance();
    registry.Clear();
    CrimsonModRegistration registration{};
    registration.abi_version=CRIMSON_MOD_SETTINGS_ABI_VERSION;
    registration.struct_size=sizeof(registration);
    registration.mod_id="numeric_coercion_test";
    registration.fallback_name="Numeric Coercion";
    registration.get_tabs=[](const char*,CrimsonModTabList* out,void*) -> int {
        static CrimsonModTabDescriptor tabs[]={{"settings","Settings"}};
        out->tabs=tabs;out->tab_count=1;return 1;
    };
    registration.get_tab_content=[](const char*,const char*,CrimsonModTabContent* out,void*) -> int {
        static CrimsonModSettingItem items[3];
        items[0]=crimson::Slider("float_int","Float with int",2.5f,0,10,.05f,"%.2f");
        items[0].current_value=crimson::Value(3);
        items[1]=crimson::IntSlider("int_float","Int with float",1,0,10);
        items[1].current_value=crimson::Value(4.6f);
        items[2]=crimson::Slider("out_of_range","Out of range",2,0,10,.5f,"%.1f");
        items[2].current_value=crimson::Value(20.0f);
        static CrimsonModSection section{"values","Values",items,3};
        out->sections=&section;out->section_count=1;return 1;
    };
    COERCE_CHECK(TestApi().register_mod(&registration));
    registry.EnsureModTabsLoaded(0,"eng");
    registry.EnsureTabContentLoaded(0,0,"eng");
    const auto itemAt=[&](std::size_t i){return registry.GetModsSnapshot()[0].tabs[0].sections[0].items[i];};
    auto floatItem=itemAt(0);
    COERCE_CHECK(floatItem.current_value.type==CRIMSON_VALUE_FLOAT && floatItem.current_value.float_val==3.0f);
    COERCE_CHECK(floatItem.default_value.type==CRIMSON_VALUE_FLOAT && floatItem.default_value.float_val==2.5f);
    COERCE_CHECK(ModRegistry::FormatItemValue(floatItem)=="3.00");
    COERCE_CHECK(FormatItemValueText(floatItem)=="3.00");
    const auto intItem=itemAt(1);
    COERCE_CHECK(intItem.current_value.type==CRIMSON_VALUE_INT && intItem.current_value.int_val==5);
    COERCE_CHECK(ModRegistry::FormatItemValue(intItem)=="5");
    const auto clamped=itemAt(2);
    COERCE_CHECK(clamped.current_value.type==CRIMSON_VALUE_FLOAT && clamped.current_value.float_val==10.0f);

    // 拖动编辑以 FLOAT 提交并被注册表接受。
    // A drag edit is submitted as FLOAT and accepted by the registry.
    UiController controller;
    auto& model=controller.TestModel();
    model.tabs.resize(1);model.tabs[0].tab_key="settings";
    DisplayRow row;row.mod_id=registration.mod_id;row.item_index=0;row.kind=RowKind::Slider;
    row.sliderTrackBounds={0,0,1000,10};
    row.item=floatItem;
    BindingStepTestAccess::Drag(controller,row,500);
    floatItem=itemAt(0);
    COERCE_CHECK(floatItem.current_value.type==CRIMSON_VALUE_FLOAT && std::fabs(floatItem.current_value.float_val-5.0f)<1e-4f);
    COERCE_CHECK(ModRegistry::FormatItemValue(floatItem)=="5.00");

    // 运行时更新同样统一类型。
    // Runtime updates coerce the type as well.
    auto update=crimson::Slider("float_int","Float with int",2.5f,0,10,.05f,"%.2f");
    update.current_value=crimson::Value(7);
    COERCE_CHECK(TestApi().update_item(registration.mod_id,"settings","float_int",&update));
    floatItem=itemAt(0);
    COERCE_CHECK(floatItem.current_value.type==CRIMSON_VALUE_FLOAT && floatItem.current_value.float_val==7.0f);

    // 格式化器自身也按 is_integer 转换取值，不会把 int 传给 %.2f。
    // The formatters themselves convert by is_integer and never pass an int to %.2f.
    RegisteredItem raw;
    raw.control_type=CRIMSON_CONTROL_SLIDER;raw.is_integer=false;raw.value_format="%.2f";
    raw.current_value.type=CRIMSON_VALUE_INT;raw.current_value.int_val=7;
    COERCE_CHECK(ModRegistry::FormatItemValue(raw)=="7.00");
    COERCE_CHECK(FormatItemValueText(raw)=="7.00");
    raw.is_integer=true;raw.value_format="%d";
    raw.current_value.type=CRIMSON_VALUE_FLOAT;raw.current_value.float_val=6.6f;
    COERCE_CHECK(ModRegistry::FormatItemValue(raw)=="7");
    COERCE_CHECK(FormatItemValueText(raw)=="7");
    COERCE_CHECK(TestApi().unregister_mod(registration.mod_id));
    registry.Clear();

    // C ABI 异常屏障：抛出任何异常都返回失败值。
    // C ABI exception barrier: any thrown exception yields the failure value.
    static_assert(noexcept(api::Guarded("t",0,[]{return 1;})));
    COERCE_CHECK(api::Guarded("ok",0,[]{return 7;})==7);
    COERCE_CHECK(api::Guarded("bad_alloc",0,[]() -> int { throw std::bad_alloc(); })==0);
    COERCE_CHECK(api::Guarded("runtime",std::uint64_t{0},[]() -> std::uint64_t { throw std::runtime_error("x"); })==0);
    COERCE_CHECK(api::Guarded("unknown",-1,[]() -> int { throw 42; })==-1);
    bool ran=false;
    api::GuardedVoid("void",[&]{ ran=true; throw std::bad_alloc(); });
    COERCE_CHECK(ran);
    std::puts("[PASS] TestNumericValueCoercionAndApiGuard");
    return 0;
#undef COERCE_CHECK
}
