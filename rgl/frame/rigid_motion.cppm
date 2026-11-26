module;
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <entt/entt.hpp>
export module rigid_motion;

import rlstd;
import scene_context;  // Transform / RigidMotion

namespace RGL {

/**
 * rigid_motion —— D 批（债-35 ②）逐帧刚性平移激励的**更新接缝**（rlframe，零设备调用）。
 *
 * 拆的判据 = 职责边界：animationSystem 管「采样 clip → 调色板 + 清空/换帧历史」，本模块只管
 * 「给挂了 RigidMotion 的实体按帧号从注册时的 base 重算绝对矩阵」——输入/输出类型与失效形态都
 * 不同（那边错了是动画姿态错，这边错了是刚体位移错）。触发点 = animationSystem 加本段后
 * ecs_impl.cppm 501 代码行贴 500 护栏；按职责拆，不压行数。
 *
 * 步号纯函数：不累加，故同步号跨进程逐位一致（截图锚可复现）。T1b-1 起吃
 * `FrameTime::stepIndex`（u64），不再自持帧号。delta=0 的实体不挂组件 ⟹
 * 旧场景无额外组件、零开销、逐位不变。
 */
export inline void updateRigidMotions(entt::registry& rg, uint64_t stepIndex) {
	rg.view<Transform, RigidMotion>().each([stepIndex](Transform& tf, const RigidMotion& m) {
		tf.absolute = glm::translate(glm::dmat4(1.0),
			m.deltaPerFrame * static_cast<double>(stepIndex)) * m.baseAbsolute;
		tf.world = glm::mat4(tf.absolute);
	});
}

}  // namespace RGL
