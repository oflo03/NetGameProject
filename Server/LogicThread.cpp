#include "LogicThread.h"
#include <chrono>
#include <conio.h>
#include <cstdio>
#include <thread>
#include "World.h"
#include "ClientThread.h"
#include "GameData.h"

void LogicThreadMain(bool debugMode)
{
	// [S9] LogicThreadMain: 시작 대기 후 33ms 고정 틱 실행
	constexpr auto tickInterval = std::chrono::milliseconds(GameData::LogicIntervalMs);
	std::unique_ptr<World> world;
	auto nextTick = std::chrono::steady_clock::now();
	while (serverRunning) {
		if (debugMode && _kbhit()) {
			const int key = _getch();
			if (key == 0 || key == 0xe0)
				_getch();
			else if (key == 'b' || key == 'B') {
				if (world && world->DebugEnterBossStage())
					std::puts("디버그: 보스 스테이지로 이동");
				else
					std::puts("디버그: 진행 중인 1~3스테이지에서 사용할 수 있습니다.");
			} else if (key == 'i' || key == 'I') {
				if (world)
					std::puts(world->ToggleDebugInvulnerability() ? "디버그: 플레이어 무적 켜짐" : "디버그: 플레이어 무적 꺼짐");
				else
					std::puts("디버그: 게임을 시작한 뒤 무적을 켤 수 있습니다.");
			}
		}
		if (!world)
			world = StartGame();
		else {
			world->Tick(GameData::LogicIntervalMs / 1000.0f);
			if (world->IsFinished())
				world.reset();
		}
		nextTick += tickInterval;
		const auto now = std::chrono::steady_clock::now();
		// 짧은 지연은 따라잡고, 오래 멈췄을 때만 누적 지연을 버린다.
		if (now - nextTick >= tickInterval * 5)
			nextTick = now;
		std::this_thread::sleep_until(nextTick);
	}
}

std::unique_ptr<World> StartGame()
{
	// [S9] StartGame: 맵을 준비한 뒤 대기실 정보를 한 번 복사한다.
	{
		std::lock_guard<std::mutex> lock(room.lock);
		if (room.state != ROOM_LOBBY || !room.startRequested)
			return nullptr;
	}
	TileMap initialMap;
	if (!initialMap.Load(1)) {
		std::lock_guard<std::mutex> lock(room.lock);
		room.startRequested = false;
		return nullptr;
	}
	auto world = std::make_unique<World>();
	S2C_GAME_START_PACKET start{};
	start.size = sizeof(start);
	start.type = S2C_GAME_START;
	{
		std::lock_guard<std::mutex> lock(room.lock);
		if (room.state != ROOM_LOBBY || !room.startRequested)
			return nullptr;
		room.startRequested = false;
		for (const auto& session : room.sessions) {
			if (!session.used || !session.connected || session.playerId < 0)
				continue;
			const int id = session.playerId;
			if (id >= MAX_PLAYERS || session.charType > CHAR_KNIGHT ||
				session.ready != READY_YES || start.players[id].used)
				return nullptr;
			auto& player = start.players[id];
			player.used = 1;
			player.charType = session.charType;
			player.x = GameData::PlayerSpawns[0].x + id * GameData::PlayerSpawnSpacing;
			player.y = GameData::PlayerSpawns[0].y;
		}
		if (room.hostId < 0 || room.hostId >= MAX_PLAYERS || !start.players[room.hostId].used ||
			!world->Initialize(start, std::move(initialMap)))
			return nullptr;
		room.state = ROOM_IN_GAME;
		room.leftPlayers.clear();
	}
	Broadcast(&start, sizeof(start));
	S2C_STAGE_LOAD_PACKET stage{};
	stage.size = sizeof(stage);
	stage.type = S2C_STAGE_LOAD;
	stage.stage = 1;
	Broadcast(&stage, sizeof(stage));
	return world;
}

void EndGame(GameResult result)
{
	// [S12] EndGame: 결과를 먼저 큐에 넣고 대기실 상태를 공개한다.
	S2C_GAME_END_PACKET packet{};
	packet.size = sizeof(packet);
	packet.type = S2C_GAME_END;
	packet.result = result;
	{
		std::lock_guard<std::mutex> lock(room.lock);
		if (room.state != ROOM_IN_GAME)
			return;
		for (auto& session : room.sessions) {
			if (!session.used || session.playerId < 0 || session.playerId >= MAX_PLAYERS)
				continue;
			// EnqueueSend는 sendLock만 잡으므로 잠금 순서를 지킨다.
			if (session.connected)
				EnqueueSend(&session, &packet, sizeof(packet));
			session.ready = READY_NO;
			std::lock_guard<std::mutex> inputLock(session.inputLock);
			session.input = {};
		}
		room.startRequested = false;
		room.leftPlayers.clear();
		room.state = ROOM_LOBBY;
	}
	BroadcastRoomInfo();
}
