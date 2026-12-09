#pragma once
#include <array>
#include <cstdint>
#include <vector>
#include "Protocol.h"
#include "Vector2D.h"

class World;

// [S11] 게임 로직 스레드에서 관리하는 보스 FSM 상태
class ServerBoss
{
public:
	bool active = false;
	std::int16_t hp = 0;
	Vector2D<float> pos;
	std::array<Vector2D<float>, 2> handPos{};
	std::array<std::uint8_t, 2> handType{};	// 원작 HAND 순서 (왼손, 오른손)
	float radius = 0;
	int targetPlayerId = -1;
	BossPattern pattern = BOSS_IDLE;
	std::vector<BossPattern> remainingPatterns;	// 뒤에서부터 꺼내는 패턴 순서
	float patternTime = 0;		// 경과·대기 시간은 초 단위
	float attackCooldown = 0;	// 패턴 A·C·D의 다음 조준·발사 시각 (초)
	bool attackStarted = false;
	std::uint8_t attackHand = 1;	// 패턴 C는 원작처럼 오른손부터 교대
	std::vector<Vector2D<float>> strikePositions;	// 경고한 낙뢰 위치 (살아 있는 플레이어마다 하나)
	bool initialized = false;	// 첫 틱에 손 위치와 대기 패턴 초기화

	void Update(float deltaTime, World& world);
};
