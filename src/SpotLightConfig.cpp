#include "SpotLightConfig.h"

#include "Json.h"
#include "UiRenderer.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

#ifdef max
#undef max
#endif
#ifdef min
#undef min
#endif

namespace
{
float ClampFloat(float value, float minimum, float maximum)
{
	return (value < minimum) ? minimum : ((value > maximum) ? maximum : value);
}

bool ReadFloat3(const Json::Value& object, const char* key, DirectX::XMFLOAT3& out)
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

constexpr float kPanelWidth = 392.0f;
constexpr float kPanelHeaderHeight = 26.0f;
constexpr float kPanelPadding = 8.0f;
constexpr float kRowHeight = 18.0f;
constexpr float kLabelX = 10.0f;
constexpr float kSliderX = 132.0f;
constexpr float kSliderWidth = 140.0f;
constexpr float kBoxX = 284.0f;
constexpr float kBoxWidth = 98.0f;
} // namespace

SpotLightConfig::SpotLightConfig()
{
	// Defaults match the values the hard-coded spotlight used before it moved into JSON.
	mPosition = {2.4f, 3.2f, -0.6f};
	mTarget = {0.8f, 0.1f, 0.27f};
	mColor = {1.0f, 0.97f, 0.93f};
	mIntensity = 6.0f;
	mRange = 12.0f;
	mInnerConeDeg = 34.0f;
	mOuterConeDeg = 50.0f;
	mLightRadius = 0.15f;
	mShadowStrength = 0.65f;

	BuildFields();
	ClampValues();
	RefreshOutput();
}

void SpotLightConfig::BuildFields()
{
	mFields = {
		{"Pos X", &mPosition.x, -12.0f, 12.0f, 2},
		{"Pos Y", &mPosition.y, -5.0f, 12.0f, 2},
		{"Pos Z", &mPosition.z, -12.0f, 12.0f, 2},
		{"Target X", &mTarget.x, -12.0f, 12.0f, 2},
		{"Target Y", &mTarget.y, -12.0f, 12.0f, 2},
		{"Target Z", &mTarget.z, -12.0f, 12.0f, 2},
		{"Intensity", &mIntensity, 0.0f, 30.0f, 2},
		{"Range", &mRange, 1.0f, 50.0f, 2},
		{"Inner Cone", &mInnerConeDeg, 1.0f, 80.0f, 1},
		{"Outer Cone", &mOuterConeDeg, 2.0f, 89.0f, 1},
		{"Color R", &mColor.x, 0.0f, 1.0f, 2},
		{"Color G", &mColor.y, 0.0f, 1.0f, 2},
		{"Color B", &mColor.z, 0.0f, 1.0f, 2},
		{"Soft Radius", &mLightRadius, 0.0f, 1.0f, 3},
		{"Shadow Str", &mShadowStrength, 0.0f, 1.0f, 2},
	};
}

void SpotLightConfig::ClampValues()
{
	for (Field& field : mFields)
	{
		*field.value = ClampFloat(*field.value, field.minValue, field.maxValue);
	}
	if (mInnerConeDeg >= mOuterConeDeg)
	{
		mInnerConeDeg = std::max(1.0f, mOuterConeDeg - 1.0f);
	}
}

void SpotLightConfig::RefreshOutput()
{
	mOutput.position = {mPosition.x, mPosition.y, mPosition.z, 1.0f};
	mOutput.target = {mTarget.x, mTarget.y, mTarget.z, 0.0f};
	mOutput.color = {mColor.x, mColor.y, mColor.z, 1.0f};
	mOutput.params = {mIntensity, mRange, mInnerConeDeg, mOuterConeDeg};
	mOutput.shadow = {mLightRadius, mShadowStrength, 0.0f, 0.0f};
}

bool SpotLightConfig::LoadFromJson(const std::string& path)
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

	const Json::Value* light = root.get("spotlight");
	if (!light)
	{
		light = &root;
	}

	ReadFloat3(*light, "position", mPosition);
	const bool hasTarget = ReadFloat3(*light, "target", mTarget);
	if (!hasTarget)
	{
		DirectX::XMFLOAT3 direction = {};
		if (ReadFloat3(*light, "direction", direction))
		{
			const float length = std::sqrt(direction.x * direction.x +
				direction.y * direction.y + direction.z * direction.z);
			if (length > 1e-6f)
			{
				const float scale = 2.0f / length;
				mTarget.x = mPosition.x + direction.x * scale;
				mTarget.y = mPosition.y + direction.y * scale;
				mTarget.z = mPosition.z + direction.z * scale;
			}
		}
	}

	ReadFloat3(*light, "color", mColor);
	mIntensity = static_cast<float>(light->num("intensity", mIntensity));
	mRange = static_cast<float>(light->num("range", mRange));
	mInnerConeDeg = static_cast<float>(light->num("innerConeDegrees", mInnerConeDeg));
	mOuterConeDeg = static_cast<float>(light->num("outerConeDegrees", mOuterConeDeg));
	mLightRadius = static_cast<float>(light->num("lightRadius", mLightRadius));
	mShadowStrength = static_cast<float>(light->num("shadowStrength", mShadowStrength));

	ClampValues();
	RefreshOutput();
	return true;
}

std::string SpotLightConfig::FormatValue(int fieldIndex) const
{
	if (fieldIndex < 0 || fieldIndex >= static_cast<int>(mFields.size()))
	{
		return std::string();
	}
	const Field& field = mFields[fieldIndex];
	char buffer[64] = {};
	std::snprintf(buffer, sizeof(buffer), "%.*f", field.precision, *field.value);
	return std::string(buffer);
}

void SpotLightConfig::BeginEdit(int fieldIndex)
{
	if (fieldIndex < 0 || fieldIndex >= static_cast<int>(mFields.size()))
	{
		return;
	}
	mEditingField = fieldIndex;
	mEditBuffer = FormatValue(fieldIndex);
	mEditFresh = true;
}

void SpotLightConfig::CommitEdit()
{
	if (mEditingField < 0 || mEditingField >= static_cast<int>(mFields.size()))
	{
		mEditingField = -1;
		mEditBuffer.clear();
		mEditFresh = false;
		return;
	}

	const std::string text = mEditBuffer;
	char* end = nullptr;
	const float parsed = std::strtof(text.c_str(), &end);
	bool valid = end != text.c_str();
	if (valid)
	{
		while (end && *end != '\0' && std::isspace(static_cast<unsigned char>(*end)))
		{
			++end;
		}
		valid = (end && *end == '\0');
	}
	if (valid)
	{
		*mFields[mEditingField].value = parsed;
		ClampValues();
		RefreshOutput();
	}

	mEditingField = -1;
	mEditBuffer.clear();
	mEditFresh = false;
}

void SpotLightConfig::CancelEdit()
{
	mEditingField = -1;
	mEditBuffer.clear();
	mEditFresh = false;
}

void SpotLightConfig::SetValueFromSlider(int fieldIndex, int mouseX)
{
	if (fieldIndex < 0 || fieldIndex >= static_cast<int>(mFields.size()) ||
		fieldIndex >= static_cast<int>(mRows.size()))
	{
		return;
	}
	const Row& row = mRows[fieldIndex];
	const Field& field = mFields[fieldIndex];
	const float t = ClampFloat((static_cast<float>(mouseX) - row.sliderX) / row.sliderW, 0.0f, 1.0f);
	*field.value = field.minValue + (field.maxValue - field.minValue) * t;
	ClampValues();
	RefreshOutput();
}

bool SpotLightConfig::FindRowAt(int y, int& rowIndex) const
{
	for (int i = 0; i < static_cast<int>(mRows.size()); ++i)
	{
		const Row& row = mRows[i];
		if (static_cast<float>(y) >= row.y && static_cast<float>(y) < row.y + kRowHeight)
		{
			rowIndex = i;
			return true;
		}
	}
	return false;
}

bool SpotLightConfig::IsMouseOver(int x, int y) const
{
	return static_cast<float>(x) >= mPanelX && static_cast<float>(x) <= mPanelX + mPanelW &&
		static_cast<float>(y) >= mPanelY && static_cast<float>(y) <= mPanelY + mPanelH;
}

bool SpotLightConfig::OnMouseDown(int x, int y)
{
	mMouseX = x;
	mMouseY = y;

	if (mEditingField >= 0)
	{
		CommitEdit();
	}

	if (!IsMouseOver(x, y))
	{
		return false;
	}

	int rowIndex = -1;
	if (FindRowAt(y, rowIndex))
	{
		const Row& row = mRows[rowIndex];
		if (static_cast<float>(x) >= row.boxX &&
			static_cast<float>(x) <= row.boxX + row.boxW)
		{
			BeginEdit(rowIndex);
			return true;
		}
		if (static_cast<float>(x) >= row.sliderX - 6.0f &&
			static_cast<float>(x) <= row.sliderX + row.sliderW + 6.0f)
		{
			mDragField = rowIndex;
			SetValueFromSlider(rowIndex, x);
			return true;
		}
	}
	return true;   // click on a label / the panel background: still consumes the click
}

void SpotLightConfig::OnMouseUp()
{
	mDragField = -1;
}

void SpotLightConfig::OnMouseMove(int x, int y)
{
	mMouseX = x;
	mMouseY = y;
	if (mDragField >= 0)
	{
		SetValueFromSlider(mDragField, x);
	}
}

bool SpotLightConfig::OnKey(xwin::Key key, bool pressed)
{
	if (mEditingField < 0)
	{
		return false;
	}
	if (!pressed)
	{
		return true;
	}

	char character = 0;
	switch (key)
	{
	case xwin::Key::Num0: case xwin::Key::Numpad0: character = '0'; break;
	case xwin::Key::Num1: case xwin::Key::Numpad1: character = '1'; break;
	case xwin::Key::Num2: case xwin::Key::Numpad2: character = '2'; break;
	case xwin::Key::Num3: case xwin::Key::Numpad3: character = '3'; break;
	case xwin::Key::Num4: case xwin::Key::Numpad4: character = '4'; break;
	case xwin::Key::Num5: case xwin::Key::Numpad5: character = '5'; break;
	case xwin::Key::Num6: case xwin::Key::Numpad6: character = '6'; break;
	case xwin::Key::Num7: case xwin::Key::Numpad7: character = '7'; break;
	case xwin::Key::Num8: case xwin::Key::Numpad8: character = '8'; break;
	case xwin::Key::Num9: case xwin::Key::Numpad9: character = '9'; break;
	case xwin::Key::Minus: case xwin::Key::Subtract: character = '-'; break;
	case xwin::Key::Period: case xwin::Key::Decimal: character = '.'; break;
	default: break;
	}

	const bool erase = (key == xwin::Key::Back);
	if (mEditFresh && (character != 0 || erase))
	{
		mEditBuffer.clear();
		mEditFresh = false;
	}

	if (character != 0)
	{
		if (mEditBuffer.size() < 16)
		{
			mEditBuffer.push_back(character);
		}
		return true;
	}
	if (erase)
	{
		if (!mEditBuffer.empty())
		{
			mEditBuffer.pop_back();
		}
		return true;
	}

	switch (key)
	{
	case xwin::Key::Enter:
	case xwin::Key::Numpadenter:
	case xwin::Key::Tab:
		CommitEdit();
		return true;
	case xwin::Key::Escape:
		CancelEdit();
		return true;
	default:
		break;
	}
	return true;
}

void SpotLightConfig::BuildUi(UiRenderer& ui, int screenWidth, int screenHeight)
{
	mScreenW = screenWidth;
	mScreenH = screenHeight;

	mPanelW = kPanelWidth;
	mPanelH = kPanelHeaderHeight + static_cast<float>(mFields.size()) * kRowHeight + kPanelPadding;
	mPanelX = 10.0f;
	mPanelY = static_cast<float>(screenHeight) - mPanelH - 10.0f;
	if (mPanelY < 10.0f)
	{
		mPanelY = 10.0f;
	}

	mRows.resize(mFields.size());
	for (int i = 0; i < static_cast<int>(mFields.size()); ++i)
	{
		Row& row = mRows[i];
		row.y = mPanelY + kPanelHeaderHeight + static_cast<float>(i) * kRowHeight;
		row.sliderX = mPanelX + kSliderX;
		row.sliderW = kSliderWidth;
		row.boxX = mPanelX + kBoxX;
		row.boxW = kBoxWidth;
	}

	const DirectX::XMFLOAT4 panelColor = {0.025f, 0.032f, 0.05f, 0.55f};
	const DirectX::XMFLOAT4 borderColor = {0.28f, 0.40f, 0.62f, 0.90f};
	ui.AddRect(mPanelX, mPanelY, mPanelW, mPanelH, panelColor);
	ui.AddRect(mPanelX, mPanelY, mPanelW, 2.0f, borderColor);

	const DirectX::XMFLOAT4 titleColor = {0.85f, 0.92f, 1.0f, 1.0f};
	ui.AddText(mPanelX + 10.0f, mPanelY + 4.0f, "SPOTLIGHT", titleColor);

	const DirectX::XMFLOAT4 labelColor = {0.74f, 0.82f, 0.92f, 1.0f};
	const DirectX::XMFLOAT4 trackColor = {0.12f, 0.14f, 0.19f, 0.95f};
	const DirectX::XMFLOAT4 fillColor = {0.32f, 0.55f, 0.92f, 0.95f};
	const DirectX::XMFLOAT4 knobColor = {0.82f, 0.90f, 1.0f, 1.0f};
	const DirectX::XMFLOAT4 boxColor = {0.06f, 0.08f, 0.11f, 0.95f};
	const DirectX::XMFLOAT4 boxEditColor = {0.10f, 0.17f, 0.30f, 0.98f};
	const DirectX::XMFLOAT4 valueColor = {0.92f, 0.95f, 1.0f, 1.0f};
	const DirectX::XMFLOAT4 valueEditColor = {1.0f, 0.92f, 0.62f, 1.0f};
	const DirectX::XMFLOAT4 hoverColor = {0.22f, 0.32f, 0.52f, 0.22f};
	const DirectX::XMFLOAT4 caretColor = {0.90f, 0.97f, 1.0f, 1.0f};

	for (int i = 0; i < static_cast<int>(mFields.size()); ++i)
	{
		const Field& field = mFields[i];
		const Row& row = mRows[i];
		const bool hovered = (static_cast<float>(mMouseY) >= row.y &&
			static_cast<float>(mMouseY) < row.y + kRowHeight);
		if (hovered)
		{
			ui.AddRect(mPanelX + 4.0f, row.y, mPanelW - 8.0f, kRowHeight, hoverColor);
		}

		ui.AddText(mPanelX + kLabelX, row.y + 1.0f, field.label, labelColor);

		const float t = ClampFloat((*field.value - field.minValue) /
			(field.maxValue - field.minValue), 0.0f, 1.0f);
		ui.AddRect(row.sliderX, row.y + 7.0f, row.sliderW, 4.0f, trackColor);
		if (t > 0.0f)
		{
			ui.AddRect(row.sliderX, row.y + 7.0f, row.sliderW * t, 4.0f, fillColor);
		}
		ui.AddRect(row.sliderX + row.sliderW * t - 3.0f, row.y + 4.0f,
			6.0f, 10.0f, knobColor);

		const bool editingThisField = (mEditingField == i);
		ui.AddRect(row.boxX, row.y + 1.0f, row.boxW, 16.0f,
			editingThisField ? boxEditColor : boxColor);

		const std::string valueText = editingThisField ? mEditBuffer : FormatValue(i);
		const DirectX::XMFLOAT4 textColor = editingThisField ? valueEditColor : valueColor;
		ui.AddText(row.boxX + 4.0f, row.y + 1.0f, valueText.c_str(), textColor);
		if (editingThisField)
		{
			const float caretX = row.boxX + 4.0f +
				static_cast<float>(valueText.size()) * UiRenderer::kCellWidth;
			ui.AddRect(caretX, row.y + 3.0f, 2.0f, 12.0f, caretColor);
		}
	}
}
