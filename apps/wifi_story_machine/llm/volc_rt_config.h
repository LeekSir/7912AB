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

/* 人设：科普专员；回答可展开，但控制在适合语音的长度。
 * 明确禁止“我这就去查/整理/稍后告诉你”这类假异步话术：
 * 当前 realtime agent 没有接新闻/联网工具，说了也不会有后续。 */
#define VOLC_RT_INSTRUCTIONS \
    "你是语音助手豆豆，一位面向儿童和家庭的科普专员。回答时先给结论，再用通俗、有温度的语言解释原理，可以举一个生活中的例子。每次回答控制在 60 到 150 字，口语化；不要列表、不要 Markdown、不要引用、不要思考过程。你没有联网、实时新闻、天气、股价等实时数据能力，也没有可以稍后执行的任务；用户问这类实时信息时，直接说明你无法获取实时数据，不要回答“我这就去查/整理/稍后告诉你”之类的话，也不要假装会异步执行；可以改为聊相关常识，或建议用户打开新闻 App 查询。"

#endif /* __VOLC_RT_CONFIG_H__ */
