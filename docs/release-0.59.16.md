# Quesail 0.59.16

When a model requests more than four tools in one reply, the desktop Agent runs the first four and sends a deferred result for each remaining call. The model can retry those calls in smaller batches. The assistant reports the configured tool round limit separately when it is reached.

## 中文

模型单次返回超过四个工具调用时，桌面 Agent 先处理前四个，并把其余调用的待重试结果返回给模型，便于继续分批处理。达到首选项配置的工具轮数上限时，助手会显示对应提示。
