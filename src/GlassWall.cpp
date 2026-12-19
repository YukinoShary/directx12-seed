#include "GlassWall.h"

#include "Json.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>

using namespace DirectX;

namespace
{
float ClampValue(float value, float minimum, float maximum)
{
	return (value < minimum) ? minimum : ((value > maximum) ? maximum : value);
}

bool ReadVec3(const Json::Value& object, const char* key, XMFLOAT3& out)
{
	const Json::Value* value = object.get(key);
	if (!value || value->type != Json::Value::Array || value->a.size() < 3)
	{
		return false;
	}
	if (value->a[0].type != Json::Value::Number ||
		value->a[1].type != Json::Value::Number ||
		value->a[2].type != Json::Value::Number)
	{
		return false;
	}
	out.x = static_cast<float>(value->a[0].n);
	out.y = static_cast<float>(value->a[1].n);
	out.z = static_cast<float>(value->a[2].n);
	return true;
}
} // namespace

GlassWall::GlassWall()
{
	BuildGeometry();
}

bool GlassWall::LoadConfigFromJson(const std::string& path)
{
    std::ifstream file(path, std::ios::binary);
    if (!file)
    {
        return false;
    }
    std::stringstream stream;
    stream << file.rdbuf();
    const std::string text = stream.str();

    Json::Value root;
    Json::Parser parser(text);
    if (!parser.parse(root) || root.type != Json::Value::Object)
    {
        return false;
    }

	const Json::Value* wall = root.get("glassWall");
	if (!wall)
	{
		wall = &root;
	}

	ReadVec3(*wall, "position", m_position);
	if (const Json::Value* rotation = wall->get("rotationYDegrees"))
	{
		if (rotation->type == Json::Value::Number)
		{
			m_rotationY = XMConvertToRadians(static_cast<float>(rotation->n));
		}
	}
	else if (const Json::Value* rotation = wall->get("rotationYRadians"))
	{
		if (rotation->type == Json::Value::Number)
		{
			m_rotationY = static_cast<float>(rotation->n);
		}
	}

	m_width = static_cast<float>(wall->num("width", m_width));
	m_height = static_cast<float>(wall->num("height", m_height));
	m_thickness = static_cast<float>(wall->num("thickness", m_thickness));
	m_alpha = static_cast<float>(wall->num("alpha", m_alpha));
	m_reflectivity = static_cast<float>(wall->num("reflectivity", m_reflectivity));
	ReadVec3(*wall, "tint", m_tint);

	m_width = std::max(m_width, 0.005f);
	m_height = std::max(m_height, 0.005f);
	m_thickness = std::max(m_thickness, 0.005f);
	m_alpha = ClampValue(m_alpha, 0.0f, 1.0f);
	m_reflectivity = ClampValue(m_reflectivity, 0.0f, 1.0f);
	m_tint.x = ClampValue(m_tint.x, 0.0f, 1.0f);
	m_tint.y = ClampValue(m_tint.y, 0.0f, 1.0f);
	m_tint.z = ClampValue(m_tint.z, 0.0f, 1.0f);

	BuildGeometry();
	return true;
}

XMMATRIX GlassWall::GetWorldMatrix() const
{
	return XMMatrixRotationY(m_rotationY) *
		XMMatrixTranslation(m_position.x, m_position.y, m_position.z);
}

void GlassWall::BuildGeometry()
{
	const float hx = m_width * 0.5f;
	const float hy = m_height * 0.5f;
	const float hz = m_thickness * 0.5f;

	struct Face
	{
		XMFLOAT3 normal;
		XMFLOAT3 corners[4];
	};
	const Face faces[6] = {
		{{0, 0, 1},  {{-hx, -hy, hz},  {-hx, hy, hz},  {hx, hy, hz},   {hx, -hy, hz}}},
		{{0, 0, -1}, {{hx, -hy, -hz},  {hx, hy, -hz},  {-hx, hy, -hz}, {-hx, -hy, -hz}}},
		{{1, 0, 0},  {{hx, -hy, hz},   {hx, hy, hz},   {hx, hy, -hz},  {hx, -hy, -hz}}},
		{{-1, 0, 0}, {{-hx, -hy, -hz}, {-hx, hy, -hz}, {-hx, hy, hz},  {-hx, -hy, hz}}},
		{{0, 1, 0},  {{-hx, hy, hz},   {-hx, hy, -hz}, {hx, hy, -hz},  {hx, hy, hz}}},
		{{0, -1, 0}, {{-hx, -hy, -hz}, {-hx, -hy, hz}, {hx, -hy, hz},  {hx, -hy, -hz}}},
	};

	m_vertices.clear();
	m_indices.clear();
	for (const Face& face : faces)
	{
		const uint16_t base = static_cast<uint16_t>(m_vertices.size());
		for (const XMFLOAT3& corner : face.corners)
		{
			m_vertices.push_back({corner, face.normal, {0.0f, 0.0f}});
		}
			// Outward-facing front faces for D3D's default (clockwise) winding.
			const uint16_t indices[6] = {0, 2, 1, 0, 3, 2};
		for (const uint16_t index : indices)
		{
			m_indices.push_back(static_cast<uint16_t>(base + index));
		}
	}
}
