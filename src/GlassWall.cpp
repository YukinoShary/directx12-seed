#include "GlassWall.h"

using namespace DirectX;

GlassWall::GlassWall(float height, float width, float thickness, float transmittance)
	: m_height(height)
	, m_width(width)
	, m_thickness(thickness)
	, m_transmittance(std::clamp(transmittance, 0.0f, 1.0f))
{
	BuildGeometry();
}

XMMATRIX GlassWall::GetWorldMatrix() const
{
	return XMMatrixRotationY(m_rotationY) * XMMatrixTranslation(m_position.x, m_position.y, m_position.z);
}

void GlassWall::BuildGeometry()
{
	const float hx = m_width * 0.5f;
	const float hy = m_height * 0.5f;
	const float hz = m_thickness * 0.5f;

	struct Face { XMFLOAT3 n; XMFLOAT3 c[4]; };
	const Face faces[6] = {
		{ { 0, 0, 1 },  { { -hx, -hy, hz },  { -hx, hy, hz },  { hx, hy, hz },   { hx, -hy, hz } } },
		{ { 0, 0, -1 }, { { hx, -hy, -hz },  { hx, hy, -hz },  { -hx, hy, -hz }, { -hx, -hy, -hz } } },
		{ { 1, 0, 0 },  { { hx, -hy, hz },   { hx, hy, hz },   { hx, hy, -hz },  { hx, -hy, -hz } } },
		{ { -1, 0, 0 }, { { -hx, -hy, -hz }, { -hx, hy, -hz }, { -hx, hy, hz },  { -hx, -hy, hz } } },
		{ { 0, 1, 0 },  { { -hx, hy, hz },   { -hx, hy, -hz }, { hx, hy, -hz },  { hx, hy, hz } } },
		{ { 0, -1, 0 }, { { -hx, -hy, -hz }, { -hx, -hy, hz }, { hx, -hy, hz },  { hx, -hy, -hz } } },
	};

	m_vertices.clear();
	m_indices.clear();
	for (const Face& f : faces)
	{
		const uint16_t base = static_cast<uint16_t>(m_vertices.size());
		for (const XMFLOAT3& p : f.c)
			m_vertices.push_back({ p, f.n });
		const uint16_t idx[6] = { 0, 1, 2, 0, 2, 3 };
		for (uint16_t i : idx)
			m_indices.push_back(static_cast<uint16_t>(base + i));
	}
}
