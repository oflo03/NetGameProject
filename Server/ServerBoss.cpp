#include "ServerBoss.h"
#include "World.h"
#include "GameData.h"
#include "ServerEnemy.h"
#include "Bullet.h"
#include <algorithm>
#include <cmath>
#include <random>

void ServerBoss::Update(float deltaTime, World& world)
{
	// [S11] ServerBoss::Update: 대기, 패턴 A~D, 소환, 사망을 실행한다.
	if (!active || !std::isfinite(deltaTime) || deltaTime <= 0)
		return;

	constexpr float originalTick = 1.0f / GameData::OriginalUpdatesPerSecond;
	constexpr float idleSeconds = 260 * originalTick;
	constexpr float patternSeconds = 600 * originalTick;
	constexpr float patternBSeconds = 130 / 10.0f;	// 원작 time += frame_time * 10
	constexpr float raiseSeconds = 25 * originalTick;
	constexpr float returnSeconds = 575 * originalTick;
	constexpr float chargeSeconds = 8 / 24.0f;	// 원작 attackCoolTime += frame_time * 3 * 8
	constexpr float rechargeSeconds = 5 / 24.0f;
	constexpr float radialChargeSeconds = 9 / 18.0f;	// 원작 frame_time * 2 * 9
	constexpr float radialRechargeSeconds = 10 / 18.0f;
	constexpr float lightningChargeSeconds = 5 / 10.0f;	// 원작 frame_time * 2 * 5
	constexpr float lightningRechargeSeconds = 10 / 10.0f;
	constexpr std::uint8_t patternAEffect = 12;	// Client/Effect.h의 PATTERNA
	constexpr std::uint8_t lightningEffect = 13;	// PATTERNB
	constexpr std::uint8_t patternCEffect = 14;	// PATTERNC
	constexpr std::uint8_t warningEffect = 15;		// PATTERND
	constexpr std::uint8_t teleportEffect = 18;	// TELEPORT
	constexpr float teleportSeconds = 1 / 4.0f;	// 원작 텔레포트 재생 시간

	auto effect = [&](std::uint8_t type, Vector2D<float> effectPos) {
		S2C_EFFECT_PACKET packet{};
		packet.size = sizeof(packet);
		packet.PacketHeader::type = S2C_EFFECT;
		packet.type = type;
		packet.x = effectPos.x;
		packet.y = effectPos.y;
		world.PushEvent(&packet, sizeof(packet));
	};

	auto enter = [&](BossPattern next) {
		pattern = next;
		patternTime = 0;
		attackCooldown = next == BOSS_A || next == BOSS_C || next == BOSS_D ? raiseSeconds : 0;
		attackStarted = false;
		attackHand = 1;
		strikePositions.clear();
		handPos = { pos + Vector2D<float>(-60, -10), pos + Vector2D<float>(60, -10) };
		if (next == BOSS_A)
			handType = { 0, 1 };
		else if (next == BOSS_B)
			handType = { 3, 3 };
		else if (next == BOSS_C)
			handType = { 2, 2 };
		else if (next == BOSS_D)
			handType = { 1, 2 };
		else if (next == BOSS_DEAD)
			handType = { 4, 4 };
		else
			handType = { 1, 0 };
		S2C_BOSS_PACKET packet{};
		packet.size = sizeof(packet);
		packet.type = S2C_BOSS;
		packet.pattern = next;
		world.PushEvent(&packet, sizeof(packet));
		if (next == BOSS_DEAD) {
			targetPlayerId = -1;
			remainingPatterns.clear();
			// 사망 연출 중에는 남은 잡몹과 탄환이 플레이어를 공격하지 않는다.
			for (const auto& enemy : world.enemies)
				if (enemy->active && !enemy->deathNotified) {
					S2C_ENEMY_DEAD_PACKET dead{};
					dead.size = sizeof(dead);
					dead.type = S2C_ENEMY_DEAD;
					dead.id = enemy->id;
					world.PushEvent(&dead, sizeof(dead));
				}
			world.enemies.clear();
			for (const auto& bullet : world.bullets)
				if (bullet->active) {
					S2C_BULLET_REMOVE_PACKET removed{};
					removed.size = sizeof(removed);
					removed.type = S2C_BULLET_REMOVE;
					removed.id = bullet->id;
					removed.x = bullet->pos.x;
					removed.y = bullet->pos.y;
					world.PushEvent(&removed, sizeof(removed));
				}
			world.bullets.clear();
			for (auto& player : world.players) {
				if (player.used && player.hp > 0)
					player.state = GameData::PLAYER_IDLE;
				player.attackRequested = player.interactRequested = player.swordPending = false;
				player.rollTime = player.swordTime = 0;
			}
		}
	};
	if (!initialized) {
		initialized = true;
		if (remainingPatterns.empty())
			remainingPatterns = { BOSS_D, BOSS_C, BOSS_B, BOSS_A };
		enter(hp <= 0 ? BOSS_DEAD : BOSS_IDLE);
	}
	if (hp <= 0 && pattern != BOSS_DEAD)
		enter(BOSS_DEAD);
	const auto* target = world.FindNearestPlayer(pos);
	targetPlayerId = pattern != BOSS_DEAD && target ? target->playerId : -1;
	if (pattern != BOSS_DEAD && !target)
		return;

	// 상태 경계를 넘은 시간도 다음 상태에 적용한다.
	float remainingTime = deltaTime;
	while (remainingTime > 0) {
		float duration;
		switch (pattern) {
		case BOSS_IDLE: duration = idleSeconds; break;
		case BOSS_A:
		case BOSS_C:
		case BOSS_D:
		case BOSS_SUMMON: duration = patternSeconds; break;
		case BOSS_B: duration = patternBSeconds; break;
		case BOSS_DEAD: duration = idleSeconds + teleportSeconds; break;
		default: return;
		}
		const float step = std::min(remainingTime, duration - patternTime);
		const float previousTime = patternTime;
		patternTime = std::min(patternTime + step, duration);
		remainingTime -= step;

		switch (pattern) {
		case BOSS_IDLE:
		case BOSS_DEAD: {
			// 원작 sin(dirX) / 2, dirX += 0.05의 초당 이동량을 적분한다.
			const float before = std::min(previousTime, idleSeconds);
			const float after = std::min(patternTime, idleSeconds);
			const float rise = 10 * (std::cos(0.01f + 5 * before) - std::cos(0.01f + 5 * after));
			pos.y += rise;
			for (auto& hand : handPos)
				hand.y += rise;
			if (pattern == BOSS_DEAD && !attackStarted && patternTime >= idleSeconds) {
				effect(teleportEffect, pos);
				attackStarted = true;
			}
			break;
		}
		case BOSS_A: {
			const float raised = std::min(patternTime, raiseSeconds);
			const float lowered = std::clamp(patternTime - returnSeconds, 0.0f, raiseSeconds);
			handPos[0] = pos + Vector2D<float>(-60, -10 - 400 * (raised - lowered));
			const auto muzzle = pos + Vector2D<float>(-60, -150);
			// 다음 조준·발사 시각을 누적해 33ms 틱에서도 누락·중복을 막는다.
			while (attackCooldown <= std::min(patternTime, 550 * originalTick)) {
				if (!attackStarted) {
					effect(patternAEffect, muzzle);
					attackStarted = true;
					attackCooldown += chargeSeconds;
				} else {
					for (const auto& player : world.players) {
						if (!player.used || player.hp <= 0)
							continue;
						const auto offset = player.pos - muzzle;
						const float length = std::hypot(offset.x, offset.y);
						if (length > 0) {
							const auto direction = offset / length;
							world.SpawnBullet(GameData::BULLET_BOSS_AIMED, GameData::BULLET_SIDE_ENEMY,
								muzzle + direction * 5, direction * 10);
						}
					}
					attackStarted = false;
					attackCooldown += rechargeSeconds;
				}
			}
			break;
		}
		case BOSS_B: {
			const float inward = std::min(patternTime, 0.4f) * GameData::OriginalUpdatesPerSecond;
			const float outward = std::clamp(patternTime - 12.6f, 0.0f, 0.4f) * GameData::OriginalUpdatesPerSecond;
			handPos[0] = pos + Vector2D<float>(-60 + inward - outward, -10);
			handPos[1] = pos + Vector2D<float>(60 - inward + outward, -10);
			if (!attackStarted && patternTime >= 1.0f) {
				for (int arm = 0; arm < 4; ++arm)
					for (int bullet = 0; bullet < 40; ++bullet) {
						const auto offset = Vector2D<float>(10.0f + bullet * 30, 0).Rotate(arm * 90.0f);
						world.SpawnBullet(GameData::BULLET_BOSS_ORBIT, GameData::BULLET_SIDE_ENEMY, pos + offset, pos);
					}
				attackStarted = true;
			}
			break;
		}
		case BOSS_C: {
			const float spread = (std::min(patternTime, raiseSeconds) -
				std::clamp(patternTime - returnSeconds, 0.0f, raiseSeconds)) * GameData::OriginalUpdatesPerSecond;
			handPos[0] = pos + Vector2D<float>(-60 - spread, -10 - 2 * spread);
			handPos[1] = pos + Vector2D<float>(60 + 2 * spread, -10 + spread);
			while (attackCooldown <= std::min(patternTime, returnSeconds)) {
				const auto origin = pos + (attackHand == 0 ? Vector2D<float>(-85, -60) : Vector2D<float>(110, 15));
				if (!attackStarted) {
					if (attackCooldown + radialChargeSeconds > returnSeconds)
						break;
					effect(patternCEffect, origin);
					attackStarted = true;
					attackCooldown += radialChargeSeconds;
				} else {
					Vector2D<float> direction(2, 0);
					for (int bullet = 0; bullet < 40; ++bullet) {
						direction.Rotate(9);
						world.SpawnBullet(GameData::BULLET_BOSS_RADIAL, GameData::BULLET_SIDE_ENEMY,
							origin + direction, direction * 2);
					}
					attackHand = 1 - attackHand;
					attackStarted = false;
					attackCooldown += radialRechargeSeconds;
				}
			}
			break;
		}
		case BOSS_D: {
			const float inward = (std::min(patternTime, raiseSeconds) -
				std::clamp(patternTime - returnSeconds, 0.0f, raiseSeconds)) * GameData::OriginalUpdatesPerSecond;
			handPos[0] = pos + Vector2D<float>(-60 + inward, -10);
			handPos[1] = pos + Vector2D<float>(60 - inward, -10);
			while (attackCooldown <= std::min(patternTime, returnSeconds)) {
				if (!attackStarted) {
					if (attackCooldown + lightningChargeSeconds > returnSeconds)
						break;
					// 경고를 보낸 위치를 고정해 낙뢰 판정과 일치시킨다.
					strikePositions.clear();
					for (const auto& player : world.players) {
						if (!player.used || player.hp <= 0)
							continue;
						strikePositions.push_back(player.pos);
						effect(warningEffect, player.pos + Vector2D<float>(0, 22 - 1100));
					}
					attackStarted = true;
					attackCooldown += lightningChargeSeconds;
				} else {
					for (const auto& strike : strikePositions) {
						effect(lightningEffect, strike + Vector2D<float>(0, 22 - 130));
						// 원작 낙뢰 박스: x ± 38, y - 5 ~ + 20. 경계만 닿으면 제외한다.
						for (auto& player : world.players) {
							const auto offset = player.pos - strike;
							if (std::abs(offset.x) < player.size.x + 38 &&
								offset.y + player.size.y > -5 && offset.y - player.size.y < 20)
								world.DamagePlayer(player, 1);
						}
					}
					attackStarted = false;
					attackCooldown += lightningRechargeSeconds;
				}
			}
			break;
		}
		case BOSS_SUMMON:
			if (!attackStarted && patternTime >= 50 * originalTick)
				world.SpawnWave();
			break;
		}
		if (patternTime >= duration) {
			if (pattern == BOSS_DEAD) {
				active = false;
				return;
			} else if (pattern == BOSS_IDLE) {
				if (remainingPatterns.empty())
					enter(BOSS_SUMMON);
				else {
					const auto next = remainingPatterns.back();
					remainingPatterns.pop_back();
					enter(next);
				}
			} else {
				if (pattern == BOSS_SUMMON) {
					remainingPatterns = { BOSS_D, BOSS_C, BOSS_B, BOSS_A };
					static thread_local std::mt19937 random(std::random_device{}());
					std::shuffle(remainingPatterns.begin(), remainingPatterns.end(), random);
				}
				enter(BOSS_IDLE);
			}
		}
	}
}
