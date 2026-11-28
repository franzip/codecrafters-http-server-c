#include <errno.h>
#include <netinet/in.h>
#include <netinet/ip.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define DELIMITER "/"
#define MATCH_PATTERN "echo"

void cleanup(int client, int server, char *uri) {
  free(uri);
  close(client);
  close(server);
}

int main() {
  // Disable output buffering
  setbuf(stdout, NULL);
  setbuf(stderr, NULL);

  // You can use print statements as follows for debugging, they'll be visible
  // when running tests.
  printf("Logs from your program will appear here!\n");

  int server_fd;

  socklen_t client_addr_len;
  struct sockaddr_in client_addr;

  server_fd = socket(AF_INET, SOCK_STREAM, 0);
  if (server_fd == -1) {
    printf("Socket creation failed: %s...\n", strerror(errno));
    return 1;
  }

  // Since the tester restarts your program quite often, setting SO_REUSEADDR
  // ensures that we don't run into 'Address already in use' errors
  int reuse = 1;
  if (setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) <
      0) {
    printf("SO_REUSEADDR failed: %s \n", strerror(errno));
    return 1;
  }

  struct sockaddr_in serv_addr = {
      .sin_family = AF_INET,
      .sin_port = htons(4221),
      .sin_addr = {htonl(INADDR_ANY)},
  };

  if (bind(server_fd, (struct sockaddr *)&serv_addr, sizeof(serv_addr)) != 0) {
    printf("Bind failed: %s \n", strerror(errno));
    return 1;
  }

  int connection_backlog = 5;
  if (listen(server_fd, connection_backlog) != 0) {
    printf("Listen failed: %s \n", strerror(errno));
    return 1;
  }

  printf("Waiting for a client to connect...\n");
  client_addr_len = sizeof(client_addr);

  int client_fd =
      accept(server_fd, (struct sockaddr *)&client_addr, &client_addr_len);

  if (client_fd < 0) {
    printf("Accept failed: %s \n", strerror(errno));
    return 1;
  }
  printf("Client connected\n");

  char request[1024];

  ssize_t bytes_read = read(client_fd, request, sizeof(request) - 1);
  request[1023] = '\0';

  if (bytes_read < 0) {
    printf("Read failed");
    return 1;
  }

  char *match = strtok(request, " ");
  match = strtok(NULL, " ");
  char *uri = malloc(sizeof(match));
  strcpy(uri, match);

  match = strtok(uri, DELIMITER);

  char *response;

  if (match == NULL) {
    response = "HTTP/1.1 200 OK\r\n\r\n";
    send(client_fd, response, strlen(response), 0);
    cleanup(client_fd, server_fd, uri);
    return 0;
  }

  if (strcmp(match, MATCH_PATTERN) != 0) {
    response = "HTTP/1.1 404 Not Found\r\n\r\n";
    send(client_fd, response, strlen(response), 0);
    cleanup(client_fd, server_fd, uri);
    return 0;
  }

  match = strtok(NULL, DELIMITER);
  int clen = strlen(match);

  const char *fmt = "HTTP/1.1 200 OK\r\nContent-Type: "
                    "text/plain\r\nContent-Length: %zu\r\n\r\n%s";

  int needed = snprintf(NULL, 0, fmt, clen, match) + 1;
  if (needed < 0) {
    return -1;
  }

  response = malloc(needed);

  if (!response) {
    return -1;
  }

  snprintf(response, needed, fmt, clen, match);

  send(client_fd, response, strlen(response), 0);

  cleanup(client_fd, server_fd, uri);
  free(response);

  return 0;
}
