// 由 tools/ffi/apigen.py 从 C++ AST 生成；**不要手改**。
// 来源：../../tools/lua_graph_plan_api.hpp
// 重新生成：python3 tools/ffi/apigen.py bind --header ../../tools/lua_graph_plan_api.hpp --module lua_graph_plan_bindings --function registerGraphPlanBindings
//
// 只生成绑定胶水（Borrowable/OwnedType/SharedType + Method）；类的方法体仍手写。
// 所有权档来自类声明上的 `@ffi ownership borrowed|owned|shared`，生成器不猜。

export module lua_graph_plan_bindings;
import lua.embed;
import lua_graph_plan_builder;
namespace Knodax {

/** 注册 API 头声明的全部类与方法（生成物；调用点只需 import 本模块）。 */
export void registerGraphPlanBindings(lua::embed::State& state) {
  state.Borrowable<AttachmentBuilder>("AttachmentBuilder");
  state.Borrowable<GraphPlan>("GraphPlan");
  state.Borrowable<PassBuilder>("PassBuilder");
  state.Method<&AttachmentBuilder::extent>("AttachmentBuilder", "extent");
  state.Method<&AttachmentBuilder::extent_base>("AttachmentBuilder", "extent_base");
  state.Method<&AttachmentBuilder::extent_scale>("AttachmentBuilder", "extent_scale");
  state.Method<&AttachmentBuilder::history>("AttachmentBuilder", "history");
  state.Method<&AttachmentBuilder::mip_levels>("AttachmentBuilder", "mip_levels");
  state.Method<&AttachmentBuilder::reserved>("AttachmentBuilder", "reserved");
  state.Method<&AttachmentBuilder::resident>("AttachmentBuilder", "resident");
  state.Method<&AttachmentBuilder::storage_image>("AttachmentBuilder", "storage_image");
  state.Method<&AttachmentBuilder::storage_mip_chain>("AttachmentBuilder", "storage_mip_chain");
  state.Method<&GraphPlan::active_feature>("GraphPlan", "active_feature");
  state.Method<&GraphPlan::append>("GraphPlan", "append");
  state.Method<&GraphPlan::append_input>("GraphPlan", "append_input");
  state.Method<&GraphPlan::append_pass>("GraphPlan", "append_pass");
  state.Method<&GraphPlan::color_input>("GraphPlan", "color_input");
  state.Method<&GraphPlan::deferred_light>("GraphPlan", "deferred_light");
  state.Method<&GraphPlan::depth_source>("GraphPlan", "depth_source");
  state.Method<&GraphPlan::has_attachment>("GraphPlan", "has_attachment");
  state.Method<&GraphPlan::has_gbuffer_contract>("GraphPlan", "has_gbuffer_contract");
  state.Method<&GraphPlan::has_input>("GraphPlan", "has_input");
  state.Method<&GraphPlan::has_pass>("GraphPlan", "has_pass");
  state.Method<&GraphPlan::insert_after>("GraphPlan", "insert_after");
  state.Method<&GraphPlan::insert_before>("GraphPlan", "insert_before");
  state.Method<&GraphPlan::new_attachment>("GraphPlan", "new_attachment");
  state.Method<&GraphPlan::new_pass>("GraphPlan", "new_pass");
  state.Method<&GraphPlan::param_bool>("GraphPlan", "param_bool");
  state.Method<&GraphPlan::param_number>("GraphPlan", "param_number");
  state.Method<&GraphPlan::param_text>("GraphPlan", "param_text");
  state.Method<&GraphPlan::pass_count>("GraphPlan", "pass_count");
  state.Method<&GraphPlan::patch_depth_store>("GraphPlan", "patch_depth_store");
  state.Method<&GraphPlan::patch_store_op>("GraphPlan", "patch_store_op");
  state.Method<&GraphPlan::redirect_input>("GraphPlan", "redirect_input");
  state.Method<&GraphPlan::refuse>("GraphPlan", "refuse");
  state.Method<&GraphPlan::swapchain_color_consumer>("GraphPlan", "swapchain_color_consumer");
  state.Method<&PassBuilder::body_owned>("PassBuilder", "body_owned");
  state.Method<&PassBuilder::draw_source>("PassBuilder", "draw_source");
  state.Method<&PassBuilder::entry_state>("PassBuilder", "entry_state");
  state.Method<&PassBuilder::input>("PassBuilder", "input");
  state.Method<&PassBuilder::input_ops>("PassBuilder", "input_ops");
  state.Method<&PassBuilder::output>("PassBuilder", "output");
  state.Method<&PassBuilder::size_from>("PassBuilder", "size_from");
  state.Method<&PassBuilder::state>("PassBuilder", "state");
  state.Method<&PassBuilder::viewport>("PassBuilder", "viewport");
  state.Method<&PassBuilder::workgroup>("PassBuilder", "workgroup");
}

}  // namespace Knodax
