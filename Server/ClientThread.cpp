#include "ClientThread.h"
#include <cstdio>
#include <cstring>
#include <cmath>
#include <cwchar>
#include <iterator>

// ---- S3 로그인 처리 ----

void HandleLogin(Session* s, const C2S_LOGIN_PACKET* packet)
{
	wchar_t name[NAME_LEN];	// 크기는 ProcessPackets가 확인함
	std::memcpy(name, packet->name, sizeof(name));
	name[NAME_LEN - 1] = L'\0';	// 클라가 널 문자를 안 넣어 보내도 끝을 막음
	if (name[0] == L'\0')
		return;

	LoginResult result = LOGIN_OK;
	int playerId = -1;
	{
		std::lock_guard<std::mutex> lock(room.lock);
		if (s->playerId >= 0)
			return;	// 이미 로그인한 세션
		if (room.state == ROOM_IN_GAME)
			result = LOGIN_IN_GAME;	// 게임 중에는 재접속도 받지 않음
		else if (CountLoggedIn() >= MAX_PLAYERS)
			result = LOGIN_FULL;
		else if (IsNameTaken(name))
			result = LOGIN_NAME_TAKEN;
		else {
			// 비어 있는 가장 작은 playerId 발급
			bool taken[MAX_PLAYERS] = {};
			for (const Session& other : room.sessions)
				if (other.used && other.playerId >= 0)
					taken[other.playerId] = true;
			playerId = 0;
			while (taken[playerId])
				++playerId;

			s->playerId = playerId;
			std::memcpy(s->name, name, sizeof(name));
			s->charType = CHAR_MARIN;
			s->ready = READY_NO;
			if (room.hostId < 0)
				room.hostId = playerId;	// 첫 로그인이면 방장
		}
	}

	SendLoginResult(s, result, playerId < 0 ? 0 : (UINT8)playerId);
	if (result == LOGIN_OK) {
		printf("로그인 (슬롯 %d, 플레이어 %d)\n", int(s - room.sessions), playerId);
		BroadcastRoomInfo();
	}
}

bool IsNameTaken(const wchar_t* name)
{
	for (const Session& s : room.sessions)
		if (s.used && s.playerId >= 0 && std::wcscmp(s.name, name) == 0)
			return true;
	return false;
}

int CountLoggedIn()
{
	int count = 0;
	for (const Session& s : room.sessions)
		if (s.used && s.playerId >= 0)
			++count;
	return count;
}

void SendLoginResult(Session* s, LoginResult result, UINT8 playerId)
{
	S2C_LOGIN_RESULT_PACKET packet{};
	packet.size = sizeof(packet);
	packet.type = S2C_LOGIN_RESULT;
	packet.result = result;
	packet.playerId = playerId;
	EnqueueSend(s, &packet, sizeof(packet));
}

// ---- S4 대기실 처리 ----

void HandleSelectChar(Session* s, const C2S_SELECT_CHAR_PACKET* packet)
{
	if (packet->size != sizeof(C2S_SELECT_CHAR_PACKET) ||
		(packet->charType != CHAR_MARIN && packet->charType != CHAR_KNIGHT))
		return;
	{
		std::lock_guard<std::mutex> lock(room.lock);
		if (s->playerId < 0 || room.state == ROOM_IN_GAME)
			return;
		s->charType = packet->charType;
	}
	BroadcastRoomInfo();
}

void HandleReady(Session* s, const C2S_READY_PACKET* packet)
{
	if (packet->size != sizeof(C2S_READY_PACKET) ||
		(packet->ready != READY_NO && packet->ready != READY_YES))
		return;
	{
		std::lock_guard<std::mutex> lock(room.lock);
		if (s->playerId < 0 || room.state == ROOM_IN_GAME)
			return;
		s->ready = packet->ready;
	}
	BroadcastRoomInfo();
}

void HandleStart(Session* s)
{
	std::lock_guard<std::mutex> lock(room.lock);
	if (s->playerId < 0 || s->playerId != room.hostId || room.state == ROOM_IN_GAME)
		return;
	for (const Session& other : room.sessions)
		if (other.used && other.playerId >= 0 && other.ready != READY_YES)
			return;	// 레디 안 한 사람이 있음
	room.startRequested = true;	// 게임 로직 스레드의 StartGame이 확인
	printf("게임 시작 요청 (방장 %d)\n", s->playerId);
}

void BroadcastRoomInfo()
{
	// [S4] BroadcastRoomInfo: 로그인한 모든 세션에 대기실 정보 전송
	// 게임 종료 후에는 EndGame이 레디·방 상태를 정리한 뒤 호출 (게임 중 나간 사람은 빠지고, 넘겨받은 방장이 들어감)
	S2C_ROOM_INFO_PACKET packet{};
	packet.size = sizeof(packet);
	packet.type = S2C_ROOM_INFO;
	{
		std::lock_guard<std::mutex> lock(room.lock);
		packet.hostId = room.hostId < 0 ? 0xFF : (UINT8)room.hostId;
		for (const Session& s : room.sessions) {
			if (!s.used || s.playerId < 0)
				continue;
			RoomMember& member = packet.members[s.playerId];
			member.used = 1;
			member.charType = s.charType;
			member.ready = s.ready;
			std::memcpy(member.name, s.name, sizeof(member.name));
		}
	}
	Broadcast(&packet, sizeof(packet));	// Broadcast가 room.lock을 잡으니 락을 푼 뒤 호출
}

void PassHost()
{
	room.hostId = -1;
	for (const Session& s : room.sessions)
		if (s.used && s.playerId >= 0 && (room.hostId < 0 || s.playerId < room.hostId))
			room.hostId = s.playerId;
}

// ---- S5 패킷 수신 ----

void ClientThreadMain(Session* s)
{
	while (s->connected) {
		FlushSend(s);
		Sleep(1);
		RecvAll(s);
		ProcessPackets(s);
	}
	OnDisconnect(s);
}

void RecvAll(Session* s)
{
	// [S5] RecvAll: recv를 WSAEWOULDBLOCK까지 반복해 recvBuffer 뒤에 붙임, 0이나 오류면 connected = false
	while (s->recvLength < (int)sizeof(s->recvBuffer)) {
		int received = recv(s->sock, s->recvBuffer + s->recvLength, (int)sizeof(s->recvBuffer) - s->recvLength, 0);
		if (received > 0) {
			s->recvLength += received;
			continue;
		}
		if (received == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK)
			return;
		s->connected = false;	// 0이면 상대가 끊음
		return;
	}
}

void ProcessPackets(Session* s)
{
	// [S5] ProcessPackets: recvBuffer를 size 단위로 잘라 DispatchPacket 호출, 남은 조각은 앞으로 당김
	// 헤더의 size가 그 종류의 구조체 크기와 다르면 본문을 기다리지 않고 connected = false (모르는 종류도)
	constexpr int packetSizes[] = {	// C2S_LOGIN부터 차례로
		sizeof(C2S_LOGIN_PACKET), sizeof(C2S_SELECT_CHAR_PACKET), sizeof(C2S_READY_PACKET),
		sizeof(C2S_START_PACKET), sizeof(C2S_INPUT_PACKET), sizeof(C2S_INTERACT_PACKET),
	};
	static_assert(std::size(packetSizes) == size_t(C2S_INTERACT - C2S_LOGIN + 1));
	int offset = 0;
	while (s->connected && s->recvLength - offset >= (int)sizeof(PacketHeader)) {
		const PacketHeader* packet = (const PacketHeader*)(s->recvBuffer + offset);
		const int index = packet->type - C2S_LOGIN;
		if (index < 0 || index >= (int)std::size(packetSizes) || packet->size != packetSizes[index]) {
			s->connected = false;
			return;
		}
		if (s->recvLength - offset < packet->size)
			break;
		DispatchPacket(s, packet);
		offset += packet->size;
	}
	memmove(s->recvBuffer, s->recvBuffer + offset, s->recvLength - offset);
	s->recvLength -= offset;
}

void DispatchPacket(Session* s, const PacketHeader* packet)
{
	// [S5] DispatchPacket: 종류별 처리 함수 호출 (크기는 ProcessPackets가 확인함)
	switch (packet->type)
	{
	case C2S_LOGIN:
		HandleLogin(s, static_cast<const C2S_LOGIN_PACKET*>(packet));
		break;
	case C2S_SELECT_CHAR:
		HandleSelectChar(s, static_cast<const C2S_SELECT_CHAR_PACKET*>(packet));
		break;
	case C2S_READY:
		HandleReady(s, static_cast<const C2S_READY_PACKET*>(packet));
		break;
	case C2S_START:
		HandleStart(s);
		break;
	case C2S_INPUT:
		HandleInput(s, static_cast<const C2S_INPUT_PACKET*>(packet));
		break;
	case C2S_INTERACT:
		HandleInteract(s);
		break;
	default:
		s->connected = false;	// 모르는 패킷 종류
		break;
	}
}

// ---- S6 입력 처리 ----

namespace {
	constexpr UINT8 actionMask = KEY_ROLL | KEY_WEAPON_PREV | KEY_WEAPON_NEXT;

	// room.lock을 잡은 상태에서 확인
	bool CanAcceptInput(const Session& session)
	{
		return room.state == ROOM_IN_GAME && session.used && session.connected &&
			session.playerId >= 0 && session.playerId < MAX_PLAYERS;
	}
}

void HandleInput(Session* s, const C2S_INPUT_PACKET* packet)
{
	if (!s || !packet || packet->size != sizeof(C2S_INPUT_PACKET) ||
		!std::isfinite(packet->aimX) || !std::isfinite(packet->aimY))
		return;
	if (packet->weapon != WEAPON_KEEP && packet->weapon > WEAPON_ROCKET)
		return;

	std::lock_guard roomGuard(room.lock);
	if (!CanAcceptInput(*s))
		return;
	std::lock_guard inputGuard(s->inputLock);
	auto& input = s->input;
	input.keys = static_cast<InputKey>(packet->keys | (input.keys & actionMask));
	if (packet->weapon != WEAPON_KEEP)
		input.weapon = packet->weapon;
	input.aimX = packet->aimX;
	input.aimY = packet->aimY;
}

void HandleInteract(Session* s)
{
	std::lock_guard roomGuard(room.lock);
	if (!s || !CanAcceptInput(*s))
		return;
	std::lock_guard inputGuard(s->inputLock);
	s->input.interact = true;
}

InputState TakeInput(int playerId)
{
	if (playerId < 0 || playerId >= MAX_PLAYERS)
		return {};

	std::lock_guard roomGuard(room.lock);
	for (auto& session : room.sessions) {
		if (session.playerId != playerId || !CanAcceptInput(session))
			continue;
		std::lock_guard inputGuard(session.inputLock);
		const InputState input = session.input;
		session.input.keys = static_cast<InputKey>(input.keys & ~actionMask);
		session.input.weapon = WEAPON_KEEP;
		session.input.interact = false;
		return input;
	}
	return {};
}

// ---- S7 패킷 송신 ----

void EnqueueSend(Session* s, const void* packet, int size)
{
	// [S7] EnqueueSend: sendLock을 잡고 sendQueue 뒤에 패킷 바이트 추가
	const char* bytes = (const char*)packet;
	std::lock_guard<std::mutex> lock(s->sendLock);
	s->sendQueue.insert(s->sendQueue.end(), bytes, bytes + size);
}

void Broadcast(const void* packet, int size)
{
	// [S7] Broadcast: room.lock을 잡고 로그인한 모든 세션에 EnqueueSend
	std::lock_guard<std::mutex> lock(room.lock);
	for (Session& s : room.sessions) {
		if (s.used && s.playerId >= 0)
			EnqueueSend(&s, packet, size);
	}
}

// 받지 않는 클라이언트(멈춤, 신호 없이 끊김)의 송신 큐 상한 (64KB)
// 게임 중 서버→클라이언트는 초당 약 5~20KB라서 소켓 버퍼가 찬 뒤 수 초~십여 초 분량
constexpr size_t MAX_SEND_QUEUE = MAX_PACKET_SIZE * 16;

void FlushSend(Session* s)
{
	// [S7] FlushSend: sendLock을 잡고 sendQueue를 send, 보낸 만큼 앞에서 지움 (WSAEWOULDBLOCK이면 다음 루프에), 오류면 connected = false
	// 다 못 보내고 남은 양이 MAX_SEND_QUEUE를 넘으면 connected = false (큐가 끝없이 커지지 않게)
	std::lock_guard<std::mutex> lock(s->sendLock);
	int sentTotal = 0;
	while (sentTotal < (int)s->sendQueue.size()) {
		int sent = send(s->sock, s->sendQueue.data() + sentTotal, (int)s->sendQueue.size() - sentTotal, 0);
		if (sent == SOCKET_ERROR) {
			if (WSAGetLastError() != WSAEWOULDBLOCK)
				s->connected = false;
			break;
		}
		sentTotal += sent;
	}
	s->sendQueue.erase(s->sendQueue.begin(), s->sendQueue.begin() + sentTotal);
	if (s->sendQueue.size() > MAX_SEND_QUEUE) {
		printf("송신 큐 상한 초과 (슬롯 %d, %zu바이트)\n", int(s - room.sessions), s->sendQueue.size());
		s->connected = false;
	}
}

// ---- S8 접속 종료 처리 ----

void OnDisconnect(Session* s)
{
	int playerId;
	RoomState state;
	{
		std::lock_guard<std::mutex> lock(room.lock);
		playerId = s->playerId;
		state = room.state;
		if (playerId >= 0) {
			s->playerId = -1;	// 이제 Broadcast 대상이 아님
			if (state == ROOM_IN_GAME)
				room.leftPlayers.push_back((UINT8)playerId);	// 게임 로직 스레드의 RemoveLeftPlayers가 꺼냄
			if (room.hostId == playerId)
				PassHost();
		}
	}
	if (playerId >= 0 && state == ROOM_LOBBY)
		BroadcastRoomInfo();	// 남은 사람에게 나간 사람·새 방장 알림
	else if (playerId >= 0) {
		// 게임 중에는 이탈만 알리고, 새 방장은 게임이 끝날 때 EndGame의 대기실 정보로 알림
		S2C_PLAYER_LEFT_PACKET packet{};
		packet.size = sizeof(packet);
		packet.type = S2C_PLAYER_LEFT;
		packet.playerId = (UINT8)playerId;
		Broadcast(&packet, sizeof(packet));
	}
	printf("접속 종료 (슬롯 %d, 플레이어 %d)\n", int(s - room.sessions), playerId);
	ReleaseSession(s);
}

void ReleaseSession(Session* s)
{
	closesocket(s->sock);
	std::lock_guard<std::mutex> lock(room.lock);
	s->sock = INVALID_SOCKET;
	s->playerId = -1;
	std::memset(s->name, 0, sizeof(s->name));
	s->charType = CHAR_MARIN;
	s->ready = READY_NO;
	s->recvLength = 0;
	{
		std::lock_guard<std::mutex> sendGuard(s->sendLock);
		s->sendQueue.clear();
	}
	{
		std::lock_guard<std::mutex> inputGuard(s->inputLock);
		s->input = {};
	}
	s->connected = false;
	s->used = false;	// 마지막에 풀어야 RegisterSession이 다 정리된 슬롯을 받음
}
