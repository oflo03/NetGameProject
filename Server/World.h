#pragma once
#include <array>
#include <cstdint>
#include <memory>
#include <vector>
#include "Protocol.h"
#include "TileMap.h"
#include "ServerPlayer.h"

class ServerPlayer;
class ServerEnemy;
class Bullet;
class ServerBoss;
struct ServerDrop
{
	std::uint16_t id = 0;
	std::uint8_t type = 0;	// 원작 DROP 값
	Vector2D<float> pos;
	Vector2D<float> size;
	bool active = true;
};

// 게임 로직 스레드만 접근하는 월드
class World
{
	friend class ServerBoss;	// 보스 광역 공격도 월드의 플레이어를 판정한다.
private:
	std::array<ServerPlayer, MAX_PLAYERS> players{};	// 인덱스는 playerId
	std::vector<std::unique_ptr<ServerEnemy>> enemies;
	std::vector<std::unique_ptr<Bullet>> bullets;
	std::vector<ServerDrop> drops;
	std::unique_ptr<ServerBoss> boss;
	TileMap map;
	int stage = 0;
	int phase = 0;
	std::uint32_t tick = 0;
	bool finished = false;
	bool debugInvulnerable = false;
	std::uint16_t nextBulletId = 0;
	std::uint16_t nextEnemyId = 0;
	std::uint16_t nextDropId = 0;
	int spawnedStage = 0;
	int spawnedPhase = 0;
	bool portalOpen = false;
	Vector2D<float> portalPos;
	std::array<bool, MAX_PLAYERS> portalReady{};
	std::vector<std::vector<char>> events;	// 이번 틱의 Protocol.h 이벤트 패킷 바이트
	bool HitBulletTarget(const Bullet& bullet, Vector2D<float> pos, std::array<bool, MAX_PLAYERS>& hitPlayers);
	void FinishEnemyDeath(ServerEnemy& enemy);

public:
	World();
	~World();
	bool Initialize(const S2C_GAME_START_PACKET& start, TileMap initialMap);
	void Tick(float deltaTime);	// 경과 시간은 초 단위
	bool IsFinished() const { return finished; }
	void UpdatePlayers(float deltaTime);
	Bullet* SpawnBullet(std::uint8_t type, std::uint8_t side, Vector2D<float> pos, Vector2D<float> dir);
	void UpdateBullets(float deltaTime);
	void ResolveCollisions();
	void SwordSlash(ServerPlayer& player);
	void DamagePlayer(ServerPlayer& player, int damage);
	void UpdateEnemies(float deltaTime);
	const ServerPlayer* FindNearestPlayer(const Vector2D<float>& pos) const;
	void DamageEnemy(ServerEnemy& enemy, int damage);
	void SpawnWave();
	void UpdateStage();
	bool LoadStage(int nextStage, bool spawnNearBoss = false);
	bool DebugEnterBossStage();
	bool ToggleDebugInvulnerability();
	bool CheckGameEnd();		// 게임 종료가 판정되면 true
	void RemoveLeftPlayers();
	void PushEvent(const void* packet, int size);	// Protocol.h에 정의된 이벤트 패킷
	void FlushEvents();
	void SendSnapshot();
};
