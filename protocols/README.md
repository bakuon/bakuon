# 命令与事件序列化

## Protocol Buffers

适合正式 IPC 协议、插件协议和长期维护的系统。

优点：
- Schema 明确，.proto 文件可以作为协议契约。
- 支持多语言客户端。
- 二进制编码，适合高频命令事件。
- 有成熟的字段兼容和演进机制。
- 适合插件独立升级。
  
> 注意：C++ Protobuf 版本需要统一管理，不能随意混用不同运行时版本。
  
- [Protobuf 官方编程指南](https://protobuf.dev/programming-guides/?utm_source=chatgpt.com) 
- C++ [版本支持策略](https://protobuf.dev/support/version-support/?utm_source=chatgpt.com)


## Glaze
辅助选择

适合轻量级 C++ 对象序列化、JSON 配置和调试接口。

优点：
- C++20 友好。
- 编译期反射风格的序列化体验。
- JSON 读写方便。
- 适合配置、日志、开发工具。
- 不需要为每个简单数据结构维护 .proto。

> 注意：不要因为 JSON 序列化方便，就将 JSON 当作高频二进制 IPC 的默认格式。

## 建议：

| 使用场景                 | 选型                   |
| ------------------------ | ---------------------- |
| Frontend → Renderer 命令 | Protobuf               |
| Frontend → Plugin 命令   | Protobuf               |
| Renderer → Frontend 事件 | Protobuf               |
| Plugin → Frontend 事件   | Protobuf               |
| Runtime 内部 C++ 对象    | 原生 C++ 类型          |
| JSON 配置文件            | Glaze                  |
| Debug / Inspector        | Glaze                  |
| 大块图像、点云、顶点数据 | 不序列化，使用共享内存 |


```protobuf
syntax = "proto3";

package runtime.ipc;

message CommandEnvelope {
    uint64 request_id = 1;
    uint64 sequence = 2;
    uint32 protocol_version = 3;

    oneof command {
        CreateResource create_resource = 10;
        DestroyResource destroy_resource = 11;
        SubmitFrame submit_frame = 12;
        ExecuteTask execute_task = 13;
    }
}

message SharedBufferRef {
    uint64 segment_id = 1;
    uint64 offset = 2;
    uint64 size = 3;
    uint64 generation = 4;
}

message SubmitFrame {
    SharedBufferRef buffer = 1;
    uint32 width = 2;
    uint32 height = 3;
    uint32 format = 4;
}
```

注意这里的 SharedBufferRef 仅是共享内存的逻辑引用，不包含实际像素数据。

另外，我建议所有命令都使用统一 Envelope，包含：
- request_id：请求关联。
- sequence：顺序控制。
- protocol_version：协议版本。
- oneof：具体命令类型。
事件也使用对应的 Event Envelope。

控制通道建议采用长度前缀协议：

```text
[uint32 message_size][protobuf_payload]
[uint32 message_size][protobuf_payload]
[uint32 message_size][protobuf_payload]
```

这样 Socket 和 Pipe 的底层实现可以统一使用同一个消息编解码层。
