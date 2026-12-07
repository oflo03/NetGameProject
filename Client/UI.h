#pragma once
#include "Common.h"

struct PlayerSnap;
struct BossSnap;

// 플레이 중 HUD (체력, 무기, 탄약, 보스 체력바, 커서)
class UI
{
protected:
	static UI* instance;
	CImage heart, weapons, bossHp, bossHpFrame, bossHpFrame2;
	RECT ammoTextBox;
	HFONT romulus;
	TCHAR ammoText[8];
	void DrawBossHealth(HDC mDC, int hp);
	UI();
	~UI();
public:
	static UI* getInstance();
	static void release();
	void draw(HDC mDC);
	void draw(HDC mDC, const PlayerSnap& player, const BossSnap& boss);
};
