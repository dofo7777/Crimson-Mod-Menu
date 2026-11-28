#include "crimson_mod_menu.hpp"
#include "test_api_access.h"
#include "mod_discovery/cmm_registry.h"
#include "mod_discovery/cmm_numeric_step.h"
#include "overlay/ui/cmm_ui_controller.h"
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
        items[0]=crimson::Keybind("key","Key","Key:0+112");
        items[1]=crimson::GamepadBind("pad","Pad","Pad:4096");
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
    STEP_CHECK(registry.SetItemTextValue(0,0,0,0,"Key:0+112"));
    STEP_CHECK(!registry.SetItemTextValue(0,0,0,0,"Key:0+113"));
    STEP_CHECK(!registry.SetItemTextValue(0,0,0,0,"Key:0+114"));
    STEP_CHECK(!registry.SetItemTextValue(0,0,0,0,"Key:0+65"));
    STEP_CHECK(!registry.SetItemTextValue(0,0,0,0,"Key:0+1"));
    STEP_CHECK(registry.RefreshTab(registration.mod_id,"settings"));
    registry.EnsureTabContentLoaded(0,0,"eng");
    STEP_CHECK(registry.GetBindingFilter(registration.mod_id,"settings","key").Allows(false,VK_F1));
    STEP_CHECK(!registry.GetBindingFilter(registration.mod_id,"settings","key").Allows(false,VK_F2));
    CrimsonBindingFilter mouse{sizeof(mouse),CRIMSON_BIND_MOUSE};
    STEP_CHECK(TestApi().set_binding_filter(registration.mod_id,"settings","key",&mouse));
    STEP_CHECK(registry.SetItemTextValue(0,0,0,0,"Key:0+1"));
    STEP_CHECK(!registry.SetItemTextValue(0,0,0,0,"Key:0+112"));
    STEP_CHECK(TestApi().set_binding_filter(registration.mod_id,"settings","key",nullptr));
    STEP_CHECK(!registry.SetItemTextValue(0,0,0,0,"Key:0+1"));
    STEP_CHECK(TestApi().set_binding_filter(registration.mod_id,"","key",nullptr));
    STEP_CHECK(registry.SetItemTextValue(0,0,0,0,"Key:0+65"));
    STEP_CHECK(!registry.SetItemTextValue(0,0,0,0,"Key:0+1"));
    STEP_CHECK(registry.SetItemTextValue(0,0,0,0,""));
    mouse.struct_size=0;
    STEP_CHECK(!TestApi().set_binding_filter(registration.mod_id,"settings","key",&mouse));
    filter={sizeof(filter),CRIMSON_BIND_ALL,nullptr,1};
    STEP_CHECK(!TestApi().set_binding_filter(registration.mod_id,"settings","key",&filter));
    STEP_CHECK(!TestApi().set_binding_filter(registration.mod_id,"settings\nkey","key",nullptr));

    uint32_t padAllow[]={XINPUT_GAMEPAD_A,XINPUT_GAMEPAD_B},padDeny[]={XINPUT_GAMEPAD_B};
    filter={sizeof(filter),CRIMSON_BIND_GAMEPAD,padAllow,2,padDeny,1};
    STEP_CHECK(TestApi().set_binding_filter(registration.mod_id,"settings","pad",&filter));
    OwnedSettingValue value;value.type=CRIMSON_VALUE_STRING;value.str_val="Pad:4096";
    STEP_CHECK(registry.ApplySettingChange(registration.mod_id,"settings","pad",value));
    value.str_val="Pad:12288";
    STEP_CHECK(!registry.ApplySettingChange(registration.mod_id,"settings","pad",value));
    STEP_CHECK(!registry.SetItemTextValue(0,0,0,1,value.str_val));
    value.str_val="Key:0+65";
    STEP_CHECK(!registry.ApplySettingChange(registration.mod_id,"settings","pad",value));
    value.str_val="Key:0+1";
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
