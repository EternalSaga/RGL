// 由 tools/ffi/apigen.py 从 C++ AST 生成；**不要手改**。
// 来源：../../tools/lua_graph_plan_api.hpp
// 重新生成：python3 tools/ffi/apigen.py bind --header ../../tools/lua_graph_plan_api.hpp --module lua_graph_plan_bindings --function registerGraphPlanBindings
//
// 只生成绑定胶水（Borrowable/OwnedType/SharedType + Method）；类的方法体仍手写。
// 所有权档来自类声明上的 `@ffi ownership borrowed|owned|shared`，生成器不猜。

export module lua_graph_plan_bindings;
import lua.embed;
import lua_graph_plan_builder;
import math_view;
import render_graph;
import render_graph_features;
namespace Knodax {

/** 注册 API 头声明的全部类与方法（生成物；调用点只需 import 本模块）。 */
export void registerGraphPlanBindings(lua::embed::State& state) {
  state.Scalar<BufferId>("BufferId");
  state.Scalar<DepthFormat>("DepthFormat");
  state.Aggregate<ExtentSpec>("ExtentSpec");
  state.Scalar<ImageFormat>("ImageFormat");
  state.Scalar<ImageId>("ImageId");
  state.Scalar<PassId>("PassId");
  state.Scalar<PlanLookupError>("PlanLookupError");
  state.Scalar<RecipeId>("RecipeId");
  state.Scalar<RgAttachmentExtentBase>("RgAttachmentExtentBase");
  state.Scalar<RgAttachmentKind>("RgAttachmentKind");
  state.Scalar<RgLoadOp>("RgLoadOp");
  state.Scalar<RgPassKind>("RgPassKind");
  state.Scalar<RgRefusalCode>("RgRefusalCode");
  state.Scalar<RgStoreOp>("RgStoreOp");
  state.Scalar<RgUsage>("RgUsage");
  state.Scalar<ViewSpecId>("ViewSpecId");
  state.Borrowable<AttachmentBuilder>("AttachmentBuilder");
  state.Borrowable<GraphPlan>("GraphPlan");
  state.Borrowable<PassBuilder>("PassBuilder");
  state.Method<&AttachmentBuilder::depth_format>("AttachmentBuilder", "depth_format");
  state.Method<&AttachmentBuilder::extent>("AttachmentBuilder", "extent");
  state.Method<&AttachmentBuilder::extent_base>("AttachmentBuilder", "extent_base");
  state.Method<&AttachmentBuilder::extent_scale>("AttachmentBuilder", "extent_scale");
  state.Method<&AttachmentBuilder::extent_spec>("AttachmentBuilder", "extent_spec");
  state.Method<&AttachmentBuilder::history>("AttachmentBuilder", "history");
  state.Method<&AttachmentBuilder::image_format>("AttachmentBuilder", "image_format");
  state.Method<&AttachmentBuilder::mip_levels>("AttachmentBuilder", "mip_levels");
  state.Method<&AttachmentBuilder::reserved>("AttachmentBuilder", "reserved");
  state.Method<&AttachmentBuilder::resident>("AttachmentBuilder", "resident");
  state.Method<&AttachmentBuilder::storage_image>("AttachmentBuilder", "storage_image");
  state.Method<&AttachmentBuilder::storage_mip_chain>("AttachmentBuilder", "storage_mip_chain");
  state.Method<&GraphPlan::active_feature>("GraphPlan", "active_feature");
  state.Method<&GraphPlan::add_buffer>("GraphPlan", "add_buffer");
  state.Method<&GraphPlan::add_depth>("GraphPlan", "add_depth");
  state.Method<&GraphPlan::add_image>("GraphPlan", "add_image");
  state.Method<&GraphPlan::append>("GraphPlan", "append");
  state.Method<&GraphPlan::append_input>("GraphPlan", "append_input");
  state.Method<&GraphPlan::append_pass>("GraphPlan", "append_pass");
  state.Method<&GraphPlan::backprop>("GraphPlan", "backprop");
  state.Method<&GraphPlan::color_input>("GraphPlan", "color_input");
  state.Method<&GraphPlan::color_input_id>("GraphPlan", "color_input_id");
  state.Method<&GraphPlan::deferred_light>("GraphPlan", "deferred_light");
  state.Method<&GraphPlan::deferred_light_id>("GraphPlan", "deferred_light_id");
  state.Method<&GraphPlan::depth_source>("GraphPlan", "depth_source");
  state.Method<&GraphPlan::find_buffer>("GraphPlan", "find_buffer");
  state.Method<&GraphPlan::find_image>("GraphPlan", "find_image");
  state.Method<&GraphPlan::find_pass>("GraphPlan", "find_pass");
  state.Method<&GraphPlan::has_attachment>("GraphPlan", "has_attachment");
  state.Method<&GraphPlan::has_gbuffer_contract>("GraphPlan", "has_gbuffer_contract");
  state.Method<&GraphPlan::has_input>("GraphPlan", "has_input");
  state.Method<&GraphPlan::has_pass>("GraphPlan", "has_pass");
  state.Method<&GraphPlan::insert_after>("GraphPlan", "insert_after");
  state.Method<&GraphPlan::insert_before>("GraphPlan", "insert_before");
  state.Method<&GraphPlan::materialize_adjoint_image>("GraphPlan", "materialize_adjoint_image");
  state.Method<&GraphPlan::materialize_buffer>("GraphPlan", "materialize_buffer");
  state.Method<&GraphPlan::materialize_image>("GraphPlan", "materialize_image");
  state.Method<&GraphPlan::materialize_recipe_adjoint>("GraphPlan", "materialize_recipe_adjoint");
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
  state.Method<&GraphPlan::swapchain_color_consumer_id>("GraphPlan", "swapchain_color_consumer_id");
  state.Method<&PassBuilder::body_owned>("PassBuilder", "body_owned");
  state.Method<&PassBuilder::clear_color>("PassBuilder", "clear_color");
  state.Method<&PassBuilder::clear_depth>("PassBuilder", "clear_depth");
  state.Method<&PassBuilder::draw_source>("PassBuilder", "draw_source");
  state.Method<&PassBuilder::entry_state>("PassBuilder", "entry_state");
  state.Method<&PassBuilder::input>("PassBuilder", "input");
  state.Method<&PassBuilder::input_image>("PassBuilder", "input_image");
  state.Method<&PassBuilder::input_image_ops>("PassBuilder", "input_image_ops");
  state.Method<&PassBuilder::input_ops>("PassBuilder", "input_ops");
  state.Method<&PassBuilder::output>("PassBuilder", "output");
  state.Method<&PassBuilder::output_image>("PassBuilder", "output_image");
  state.Method<&PassBuilder::sample_read>("PassBuilder", "sample_read");
  state.Method<&PassBuilder::size_from>("PassBuilder", "size_from");
  state.Method<&PassBuilder::size_from_image>("PassBuilder", "size_from_image");
  state.Method<&PassBuilder::state>("PassBuilder", "state");
  state.Method<&PassBuilder::storage_image_rw>("PassBuilder", "storage_image_rw");
  state.Method<&PassBuilder::storage_image_write>("PassBuilder", "storage_image_write");
  state.Method<&PassBuilder::storage_read>("PassBuilder", "storage_read");
  state.Method<&PassBuilder::storage_write>("PassBuilder", "storage_write");
  state.Method<&PassBuilder::viewport>("PassBuilder", "viewport");
  state.Method<&PassBuilder::workgroup>("PassBuilder", "workgroup");
}

}  // namespace Knodax
