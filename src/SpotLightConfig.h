#pragma once

// Spotlight configuration + the in-game control panel.
//
// The class owns:
//   * loading the initial values from config/spotlight.json (a separate file from the
//     glass-wall config),
//   * the bottom-left UI panel (sliders and editable numeric fields),
//   * the Output struct the renderer copies into a StructuredBuffer each frame.
//
// The renderer never parses the JSON and never touches the member floats; it only reads
// GetOutput() and forwards input events.

#include "CrossWindow/CrossWindow.h"

#include <DirectXMath.h>

#include <string>
#include <vector>

class UiRenderer;

class SpotLightConfig
{
public:
	// Matches struct SpotLightData in the HLSL shaders. Five float4s = 80 bytes.
	struct Output
	{
		DirectX::XMFLOAT4 position;   // xyz: light position
		DirectX::XMFLOAT4 target;     // xyz: point the spotlight aims at (defines direction)
		DirectX::XMFLOAT4 color;      // rgb: light colour
		DirectX::XMFLOAT4 params;     // x: intensity, y: range, z: inner cone (deg), w: outer cone (deg)
		DirectX::XMFLOAT4 shadow;     // x: spherical area-light radius, y: shadow strength
	};

	SpotLightConfig();

	bool LoadFromJson(const std::string& path);
	const Output& GetOutput() const { return mOutput; }

	// Draws the panel (Begin/End of the UiRenderer is handled by the caller).
	void BuildUi(UiRenderer& ui, int screenWidth, int screenHeight);

	// Input. OnMouseDown returns true when the panel consumed the click (so the camera
	// must not start orbiting).
	bool OnMouseDown(int x, int y);
	void OnMouseUp();
	void OnMouseMove(int x, int y);
	bool OnKey(xwin::Key key, bool pressed);
	bool IsMouseOver(int x, int y) const;
	bool IsCapturingMouse() const { return mDragField >= 0; }
	bool IsEditing() const { return mEditingField >= 0; }

private:
	struct Field
	{
		const char* label;
		float* value;
		float minValue;
		float maxValue;
		int precision;
	};

	struct Row
	{
		float y = 0.0f;
		float sliderX = 0.0f;
		float sliderW = 0.0f;
		float boxX = 0.0f;
		float boxW = 0.0f;
	};

	void BuildFields();
	void ClampValues();
	void RefreshOutput();
	void BeginEdit(int fieldIndex);
	void CommitEdit();
	void CancelEdit();
	void SetValueFromSlider(int fieldIndex, int mouseX);
	std::string FormatValue(int fieldIndex) const;

	bool FindRowAt(int y, int& rowIndex) const;

	DirectX::XMFLOAT3 mPosition;
	DirectX::XMFLOAT3 mTarget;
	DirectX::XMFLOAT3 mColor;
	float mIntensity;
	float mRange;
	float mInnerConeDeg;
	float mOuterConeDeg;
	float mLightRadius;
	float mShadowStrength;

	Output mOutput;
	std::vector<Field> mFields;
	std::vector<Row> mRows;

	int mEditingField = -1;
	int mDragField = -1;
	bool mEditFresh = false;
	std::string mEditBuffer;

	int mScreenW = 0;
	int mScreenH = 0;
	int mMouseX = 0;
	int mMouseY = 0;
	float mPanelX = 0.0f;
	float mPanelY = 0.0f;
	float mPanelW = 0.0f;
	float mPanelH = 0.0f;
};
