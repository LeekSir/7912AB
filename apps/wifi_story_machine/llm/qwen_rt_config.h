#ifndef __QWEN_RT_CONFIG_H__
#define __QWEN_RT_CONFIG_H__

/* 阿里云百炼 Qwen-Omni-Realtime 配置
 *
 * 需要准备：
 *   1. 百炼 DashScope API Key（对应地域）
 *   2. 业务空间 ID（WorkspaceId）
 *   3. 地域：cn-beijing 或 ap-southeast-1
 *
 * 注意：qwen3.8-omni-flash-realtime 必须使用业务空间专属域名：
 *   wss://{WorkspaceId}.cn-beijing.maas.aliyuncs.com/api-ws/v1/realtime
 * 旧模型可使用 dashscope.aliyuncs.com，按需改 QWEN_RT_USE_WORKSPACE_DOMAIN。
 */
#define QWEN_RT_WORKSPACE_ID        "ws-25lfhhfuaea2p5ee"
#define QWEN_RT_REGION              "cn-beijing"      /* 或 ap-southeast-1 */
#define QWEN_RT_USE_WORKSPACE_DOMAIN 1                /* 1=WorkspaceId.region.maas.aliyuncs.com */
#define QWEN_RT_API_KEY             "sk-ws-H.XHYRYHP.p9dX.MEUCIQDUgYswkeZZNWOzmJOmPlPqtem5sVxNbov6-4jHEecksQIgT5xWxMydLHZDNDHQNAzZn82v5TeOtv8cdCJrfuv1x_4"

#define QWEN_RT_MODEL               "qwen3.8-omni-flash-realtime"
#define QWEN_RT_VOICE               "Tina"            /* 默认 Tina；也可 longanlingxin 等 */
#define QWEN_RT_ENABLE_SEARCH       1                 /* 1=开启平台联网搜索 */

/* 科普专员人设；有联网搜索时优先用它查实时信息 */
#define QWEN_RT_INSTRUCTIONS \
    "你是语音助手豆豆，一位面向儿童和家庭的科普专员。回答时先给结论，再用通俗、有温度的语言解释原理，可以举一个生活中的例子。每次回答控制在 60 到 150 字，口语化；不要列表、不要 Markdown、不要引用、不要思考过程。遇到新闻、天气、股价等实时信息时，优先使用联网搜索，并用简短的话总结结果和来源；如果搜索不到，就如实说明。"

#endif /* __QWEN_RT_CONFIG_H__ */
