# Copilot Instructions

## 项目指南
- 用户偏好直接使用 DirectXMath 和 DirectX 12 原生方式，避免 GLM 矩阵转换以及 DirectXTK effect/管线。
- 用户偏好不依赖 DirectXTK 的 effect/管线，要求使用传统 DirectX 方式手动创建与绑定可渲染 DirectXTK 模型的 PSO。