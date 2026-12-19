#pragma once

// Glass wall: an origin-centred box (width along X, height along Y, thickness along Z)
// rendered as a semi-transparent, reflective object. Its initial transform, dimensions
// and material values come from config/glasswall.json; the reading code lives in this
// class (independently from the spotlight config).

#include <DirectXMath.h>
#include <cstdint>
#include <string>
#include <vector>

class GlassWall
{
public:
	struct Vertex
	{
		DirectX::XMFLOAT3 position;
		DirectX::XMFLOAT3 normal;
		DirectX::XMFLOAT2 uv;
	};

	GlassWall();

	// Reads config/glasswall.json (or the path passed in). The parser lives in GlassWall.cpp
	// and is not shared with the spotlight config.
	bool LoadConfigFromJson(const std::string& path);

	DirectX::XMMATRIX GetWorldMatrix() const;

	DirectX::XMFLOAT3 GetPosition() const { return m_position; }
	float GetWidth() const { return m_width; }
	float GetHeight() const { return m_height; }
	float GetThickness() const { return m_thickness; }
	DirectX::XMFLOAT3 GetTint() const { return m_tint; }
	float GetAlpha() const { return m_alpha; }
	float GetReflectivity() const { return m_reflectivity; }

	const std::vector<Vertex>& GetVertices() const { return m_vertices; }
	const std::vector<uint16_t>& GetIndices() const { return m_indices; }

private:
	void BuildGeometry();

	float m_width = 2.0f;
	float m_height = 2.2f;
	// Roughly the character's depth (model world bbox z = 0.909).
	float m_thickness = 0.90f;
	float m_alpha = 0.22f;
	float m_reflectivity = 0.55f;
	DirectX::XMFLOAT3 m_tint{0.55f, 0.75f, 1.0f};
	DirectX::XMFLOAT3 m_position{-2.4f, 0.3f, 2.2f};
	float m_rotationY = 0.44f;

	std::vector<Vertex> m_vertices;
	std::vector<uint16_t> m_indices;
};
