#include "NetworkManager.h"
#include <WS2tcpip.h>
#include <mstcpip.h>
#include "Framework.h"
#include "Scenes.h"
#include <algorithm>
#include <climits>
#include <cstring>

NetworkManager* NetworkManager::instance = nullptr;

NetworkManager::NetworkManager()
{
}

NetworkManager* NetworkManager::getInstance()
{
	if (instance == nullptr)
		instance = new NetworkManager;
	return instance;
}

void NetworkManager::release()
{
	delete instance;
	instance = nullptr;
}

bool NetworkManager::Init()
{
	// [C1] Init: Winsock 초기화
	WSADATA wsa;
	return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
}

bool NetworkManager::Connect(const char* serverIp)
{
	// [C1] Connect: 넌블로킹 소켓 생성, connect 시작
	sockaddr_in addr{};
	addr.sin_family = AF_INET;
	addr.sin_port = htons(SERVER_PORT);
	if (inet_pton(AF_INET, serverIp, &addr.sin_addr) != 1)
		return false;

	if (sock != INVALID_SOCKET)
		closesocket(sock);
	sock = socket(AF_INET, SOCK_STREAM, 0);
	if (sock == INVALID_SOCKET)
		return false;
	u_long nonBlocking = 1;
	BOOL noDelay = TRUE;	// 작은 패킷을 모아 두지 않고 바로 보냄 (Nagle 끔)
	ioctlsocket(sock, FIONBIO, &nonBlocking);
	setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, (const char*)&noDelay, sizeof(noDelay));
	// 서버가 신호 없이 사라져도(랜선·Wi-Fi 끊김, 절전) 몇 초 안에 recv/send 오류가 나서 OnDisconnected로 가게 한다
	DWORD maxRetransmitSeconds = 5;	// 게임 중: 33ms마다 보내는 입력이 5초 동안 확인 응답을 못 받으면 끊김
	tcp_keepalive keepAlive{ 1, 3000, 1000 };	// 대기실처럼 조용할 때: 3초 동안 오간 게 없으면 1초 간격으로 확인
	DWORD returned = 0;
	setsockopt(sock, IPPROTO_TCP, TCP_MAXRT, (const char*)&maxRetransmitSeconds, sizeof(maxRetransmitSeconds));
	WSAIoctl(sock, SIO_KEEPALIVE_VALS, &keepAlive, sizeof(keepAlive), nullptr, 0, &returned, nullptr, nullptr);

	if (connect(sock, (sockaddr*)&addr, sizeof(addr)) == SOCKET_ERROR && WSAGetLastError() != WSAEWOULDBLOCK) {
		closesocket(sock);
		sock = INVALID_SOCKET;
		return false;
	}
	connectionState = ConnectionState::CS_CONNECTING;
	connectStartTime = GetTickCount64();
	return true;
}

NetworkManager::ConnectionState NetworkManager::CheckConnect()
{
	// [C1] CheckConnect: 연결 완료·진행 중·실패 확인 (3초 제한)
	if (connectionState != ConnectionState::CS_CONNECTING)
		return connectionState;

	// 넌블로킹 connect는 성공하면 쓰기 가능, 실패하면 예외 집합에 뜬다
	fd_set writeSet, errorSet;
	FD_ZERO(&writeSet);
	FD_ZERO(&errorSet);
	FD_SET(sock, &writeSet);
	FD_SET(sock, &errorSet);
	timeval noWait{};
	bool failed = select(0, nullptr, &writeSet, &errorSet, &noWait) == SOCKET_ERROR || FD_ISSET(sock, &errorSet);

	if (!failed && FD_ISSET(sock, &writeSet))
		connectionState = ConnectionState::CS_CONNECTED;
	else if (failed || GetTickCount64() - connectStartTime >= 3000) {
		closesocket(sock);
		sock = INVALID_SOCKET;
		connectionState = ConnectionState::CS_FAILED;
	}
	return connectionState;
}

void NetworkManager::RecvAll()
{
	if (sock == INVALID_SOCKET || connectionState != ConnectionState::CS_CONNECTED || receiveEnded)
		return;

	// 버퍼가 차면 이번 틱에 조립하고 다음 틱에 이어서 읽음
	while (recvLength < RECV_BUFFER_SIZE) {
		const int received = recv(sock, recvBuffer + recvLength, RECV_BUFFER_SIZE - recvLength, 0);
		if (received > 0) {
			recvLength += received;
			continue;
		}
		if (received == 0 || WSAGetLastError() != WSAEWOULDBLOCK)
			receiveEnded = true;
		break;
	}
}

void NetworkManager::ProcessPackets()
{
	constexpr int headerSize = sizeof(PacketHeader);
	int consumed = 0;
	while (recvLength - consumed >= headerSize) {
		const char* bytes = recvBuffer + consumed;
		PacketHeader header{};
		std::memcpy(&header, bytes, headerSize);
		if (header.size < headerSize || header.size > MAX_PACKET_SIZE) {
			CloseTransport();
			return;
		}
		if (header.size > recvLength - consumed)
			break;

		consumed += header.size;
		if (!stateStack.empty())
			stateStack.back()->process_packet(reinterpret_cast<const PacketHeader*>(bytes));
	}

	if (receiveEnded) {
		// 종료 직전에 받은 완성 패킷까지 전달한 뒤 정리
		CloseTransport();
		return;
	}
	if (consumed > 0) {
		recvLength -= consumed;
		std::memmove(recvBuffer, recvBuffer + consumed, recvLength);
	}
}

void NetworkManager::Send(const void* packet, int size)
{
	if (!packet || size < static_cast<int>(sizeof(PacketHeader)) || size > MAX_PACKET_SIZE ||
		sock == INVALID_SOCKET || connectionState != ConnectionState::CS_CONNECTED)
		return;

	const auto* bytes = static_cast<const char*>(packet);
	sendBuffer.insert(sendBuffer.end(), bytes, bytes + size);
}

void NetworkManager::FlushSend()
{
	if (sock == INVALID_SOCKET || connectionState != ConnectionState::CS_CONNECTED || sendBuffer.empty())
		return;

	const int length = static_cast<int>((std::min)(sendBuffer.size(), static_cast<size_t>(INT_MAX)));
	const int sent = send(sock, sendBuffer.data(), length, 0);
	if (sent > 0)
		sendBuffer.erase(sendBuffer.begin(), sendBuffer.begin() + sent);
	else if (sent == 0 || WSAGetLastError() != WSAEWOULDBLOCK)
		CloseTransport();
}

void NetworkManager::CloseTransport()
{
	Disconnect();
	OnDisconnected();
}

void NetworkManager::Disconnect()
{
	if (sock != INVALID_SOCKET)
		closesocket(sock);
	sock = INVALID_SOCKET;
	connectionState = ConnectionState::CS_DISCONNECTED;
	recvLength = 0;
	receiveEnded = false;
	sendBuffer.clear();
	playerId = -1;
}

void NetworkManager::OnDisconnected()
{
	// 서버가 끊으면 화면을 모두 지우고 타이틀(메뉴)로
	// GameTick의 송수신 단계(ProcessPackets, FlushSend)에서만 불려서 화면 함수 안에서 그 화면이 지워지는 일은 없다
	// 게임 중(PlayState·ResultState)도 같다: 서버 종료·강제 종료는 recv 0·오류로, 신호 없이 사라진 서버는
	// Connect의 TCP_MAXRT·keepalive 설정으로 몇 초 안에 오류가 나서 여기로 온다
	end_game();
	start_game(new MenuState);
}

void NetworkManager::Cleanup()
{
	Disconnect();
	WSACleanup();
}
