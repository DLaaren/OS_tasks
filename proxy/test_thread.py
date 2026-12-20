import socket

ADDRESS = ("127.0.0.1", 1234)

with socket.create_connection(ADDRESS, timeout=3) as first:
    # Первый клиент подключён, но ничего не отправляет.
    with socket.create_connection(ADDRESS, timeout=3) as second:
        second.sendall(b"hello")
        second.shutdown(socket.SHUT_WR)

        if second.recv(1) != b"":
            raise RuntimeError("Ожидалось закрытие соединения")

        print("Второй клиент обслужен, пока первый ждёт")

    first.sendall(b"hello")
    first.shutdown(socket.SHUT_WR)

    if first.recv(1) != b"":
        raise RuntimeError("Ожидалось закрытие соединения")

    print("Первый клиент тоже обслужен")