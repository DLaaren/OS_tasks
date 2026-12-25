import socket
import time

parts = [
    b"GET http://example.com/page?q=1 HTTP/1.0\r\n",
    b"Host: example.com\r\n",
    b"Connection: close\r\n",
    b"\r\n",
]

with socket.create_connection(("127.0.0.1", 1234), timeout=3) as client:
    # Отправляем заголовки постепенно, чтобы проверить накопление данных.
    for part in parts:
        client.sendall(part)
        time.sleep(0.1)

    client.shutdown(socket.SHUT_WR)

    while client.recv(4096):
        pass

print("Запрос отправлен, соединение закрыто сервером")