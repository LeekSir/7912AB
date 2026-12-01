#ifndef __VOLC_RT_CONFIG_H__
#define __VOLC_RT_CONFIG_H__

/* 火山引擎 realtime 语音 agent 配置
 * 协议/Key 来自 WS63 aitoy 工程（vendor/cvte/aitoy/sdk_config/cloud_platform_volcano.h）
 */

#define VOLC_RT_WS_URL      "wss://ai-gateway.vei.volces.com/v1/realtime?model=AG-voice-chat-agent"

/* 火山 realtime agent API Key（Bearer 鉴权） */
#define VOLC_RT_API_KEY     "sk-a8802ee8519c4f2182e43f56af8664b5fe1ezgwfsukzxxrs"

/* TTS 音色（与 WS63 工程一致） */
#define VOLC_RT_TTS_SPEAKER "zh_female_vv_jupiter_bigtts"

/* 人设：口语化、简短 */
#define VOLC_RT_INSTRUCTIONS \
    "你是嵌入式语音助手豆豆。口语化、有温度地回答，但回复必须简短（20字以内一句话），不要列表、不要引用、不要思考过程。"

#endif /* __VOLC_RT_CONFIG_H__ */
