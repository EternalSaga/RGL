module;
// 入口模块 main 的主接口单元：只做接口分片 re-export。
// 各 main:* 分区直接 import 需要的 :contract_* 分片，不再 import 整个 main ——
// 否则每个分区都会继承主接口的全部 import 闭包（实测峰值内存根因）。
export module main;

export import :subsystem_contract;
export import :contract_common;
export import :contract_startup;
export import :contract_scene_io;
export import :contract_editor_session;
export import :contract_editor;
export import :contract_assets;
export import :contract_graph_types;
export import :contract_graph;
export import :contract_assets_ops;
export import :contract_scene_ops;
export import :contract_pipeline_setup;
export import :contract_pass_registration;
export import :contract_tlas_slots;
export import :contract_rtgi;
export import :contract_subsystems;
export import :contract_meshlet;
export import :contract_render_backend;
