import argparse
import hashlib
import json
from pathlib import Path

import numpy as np
import onnxruntime as ort
from transformers import PreTrainedTokenizerFast


LABELS = {
    "action": [
        "人物捂脸",
        "人物大笑",
        "人物哭泣",
        "人物流泪",
        "人物摇头",
        "人物点头",
        "人物鼓掌",
        "人物竖起大拇指",
        "人物摊手",
        "人物叉腰",
        "人物跪下",
        "人物鞠躬",
        "人物拥抱",
        "人物挥手告别",
        "人物瞪眼",
        "人物翻白眼",
        "人物沉默凝视",
        "人物指着对方",
        "人物逃跑",
        "人物庆祝",
    ],
    "emotion": [
        "开心大笑",
        "震惊呆住",
        "生气愤怒",
        "委屈想哭",
        "悲伤难过",
        "尴尬无语",
        "嫌弃鄙视",
        "疑惑不解",
        "得意骄傲",
        "害羞脸红",
        "疲惫心累",
        "绝望崩溃",
        "感动泪目",
        "紧张害怕",
        "冷漠敷衍",
        "阴阳怪气",
        "破防难绷",
        "期待兴奋",
        "无奈叹气",
        "认真严肃",
    ],
    "intent": [
        "表达感谢",
        "表达道歉",
        "表示收到",
        "表示同意",
        "表示拒绝",
        "表示质疑",
        "表示震惊",
        "表示无语",
        "表示赞美",
        "表示安慰",
        "表示鼓励",
        "表示催促",
        "表示庆祝",
        "表示欢迎",
        "表示告别",
        "请求帮助",
        "表达关心",
        "表达想念",
        "表达不满",
        "结束话题",
    ],
    "context": [
        "看到离谱内容时回复",
        "被对方逗笑时回复",
        "不知道说什么时回复",
        "对方说得很有道理时回复",
        "不相信对方说法时回复",
        "催对方快一点时回复",
        "安慰难过的人时回复",
        "承认自己错误时回复",
        "收到任务安排时回复",
        "庆祝成功或好消息时回复",
        "敷衍结束聊天时回复",
        "阴阳讽刺对方时回复",
        "被戳中痛点破防时回复",
        "看到尴尬场面时回复",
        "拒绝不合理要求时回复",
        "夸奖对方很厉害时回复",
        "表达亲密贴贴时回复",
        "对方很久不回消息时回复",
        "遇到坏消息心态崩了时回复",
        "反问对方认真的吗",
    ],
    "negative": [
        "不适合表达感谢",
        "不适合表达同意",
        "不适合安慰别人",
        "不适合正式道歉",
        "不适合严肃通知",
        "包含攻击或辱骂含义",
        "包含拒绝或反对含义",
        "包含悲伤或哭泣含义",
        "包含嘲讽或阴阳含义",
        "包含冷漠或敷衍含义",
    ],
}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--model", required=True)
    parser.add_argument("--tokenizer", required=True)
    parser.add_argument("--output", required=True)
    args = parser.parse_args()

    tokenizer = PreTrainedTokenizerFast(tokenizer_file=args.tokenizer)
    session = ort.InferenceSession(
        args.model, providers=["CPUExecutionProvider"]
    )
    rows = []
    for category, labels in LABELS.items():
        encoded = tokenizer(
            labels,
            padding="max_length",
            truncation=True,
            max_length=64,
            return_tensors="np",
        )["input_ids"].astype(np.int64)
        vectors = session.run(["pooler_output"], {"input_ids": encoded})[0]
        norms = np.linalg.norm(vectors, axis=1, keepdims=True)
        vectors = vectors / np.maximum(norms, 1e-12)
        for label, vector, tokens in zip(labels, vectors, encoded):
            rows.append(
                {
                    "category": category,
                    "label": label,
                    "tokens": tokens.tolist(),
                    "vector": [round(float(value), 8) for value in vector],
                }
            )

    document = {
        "schema_version": 1,
        "model_id": "siglip2-so400m-patch14-384-int8-text",
        "revision": "8ecf3f2bbb135bec33f4bb721c11479bf6a8a254",
        "dimension": 1152,
        "maximum_tokens": 64,
        "labels": rows,
    }
    payload = json.dumps(
        document, ensure_ascii=False, separators=(",", ":"), sort_keys=True
    ).encode("utf-8")
    output = Path(args.output)
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_bytes(payload)
    print(f"LABELS={len(rows)}")
    print(f"BYTES={len(payload)}")
    print(f"SHA256={hashlib.sha256(payload).hexdigest().upper()}")


if __name__ == "__main__":
    main()
