#pragma once

#include <DirectXMath.h>
#include <algorithm>
#include <cstdint>
#include <vector>

// std::clamp is C++17 and this project builds as C++14, so use a local helper.
inline float ClampUnit(float value)
{
	return (value < 0.0f) ? 0.0f : ((value > 1.0f) ? 1.0f : value);
}

// 玻璃墙：以原点为中心的长方体，宽(X) x 高(Y) x 厚(Z)。
// 透光率直接作为材质 alpha（0 = 不透光，1 = 完全透明）。
class GlassWall
{
public:
	struct Vertex
	{
		DirectX::XMFLOAT3 position;
		DirectX::XMFLOAT3 normal;
	};

	GlassWall(float height, float width, float thickness, float transmittance);

	float GetHeight() const { return m_height; }
	float GetWidth() const { return m_width; }
	float GetThickness() const { return m_thickness; }
	float GetTransmittance() const { return m_transmittance; }
	void SetTransmittance(float transmittance) { m_transmittance = ClampUnit(transmittance); }

	// 提供给 shader 材质常量缓冲的颜色，alpha = 透光率
	DirectX::XMFLOAT4 GetMaterialColor() const
	{
		return DirectX::XMFLOAT4(m_tint.x, m_tint.y, m_tint.z, m_transmittance);
	}
	void SetTint(const DirectX::XMFLOAT3& tint) { m_tint = tint; }

	DirectX::XMMATRIX GetWorldMatrix() const;
	void SetPosition(const DirectX::XMFLOAT3& position) { m_position = position; }
	void SetRotationY(float radians) { m_rotationY = radians; }

	const std::vector<Vertex>& GetVertices() const { return m_vertices; }
	const std::vector<uint16_t>& GetIndices() const { return m_indices; }

private:
	void BuildGeometry();

	float m_height;
	float m_width;
	float m_thickness;
	float m_transmittance;
	DirectX::XMFLOAT3 m_tint{ 0.6f, 0.8f, 0.9f };
	DirectX::XMFLOAT3 m_position{ 0.0f, 0.0f, 0.0f };
	float m_rotationY = 0.0f;

	std::vector<Vertex> m_vertices;
	std::vector<uint16_t> m_indices;
};
