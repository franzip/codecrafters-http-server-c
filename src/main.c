#include <errno.h>
#include <netinet/in.h>
#include <netinet/ip.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define COLON 58
#define SPACE 32
#define DEL_ASCII 47
#define DELIMITER "/"
#define ROOT_URI "/"
#define ECHO_URI "/echo"
#define USER_AGENT_URI "/user-agent"
#define FILES_URI "/files/"
#define RESPONSE_EMPTY_OK "HTTP/1.1 200 OK\r\n\r\n"
#define RESPONSE_TEXT_OK                                                       \
  "HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Length: "                    \
  "%zu\r\n\r\n%s"
#define RESPONSE_BIN_OK                                                        \
  "HTTP/1.1 200 OK\r\nContent-Type: "                                          \
  "application/octet-stream\r\nContent-Length: "                               \
  "%zu\r\n\r\n%s"
#define RESPONSE_NOT_FOUND "HTTP/1.1 404 Not Found\r\n\r\n"

typedef struct server_opts {
  unsigned int file_srv_mounted : 1;
  char *file_path;
} server_opts;

typedef struct request_ctx {
  server_opts *opts;
  int *client_fd;
} request_ctx;

void cleanup_res(request_ctx *req) {
  free(req->client_fd);
  free(req->opts);
  free(req);
}

server_opts *get_server_opts(int argc, char **argv) {
  server_opts *opts = malloc(sizeof(*opts));

  if (opts == NULL) {
    free(opts);
    return NULL;
  }

  opts->file_path = NULL;
  opts->file_srv_mounted = 0;

  if (argc >= 3 && strcmp(argv[1], "--directory") == 0) {
    const char *orig_path = argv[2];
    size_t len = strlen(orig_path);
    char *path = NULL;

    if (len > 0 && orig_path[len - 1] != '/') {
      path = malloc(len + 2);

      if (path == NULL) {
        printf("Malloc failed: %s \n", strerror(errno));
        free(opts);
        return NULL;
      }

      memcpy(path, orig_path, len);
      path[len] = '/';
      path[len + 1] = '\0';
    } else {
      path = malloc(len + 1);

      if (path == NULL) {
        free(opts);
        printf("Malloc failed: %s \n", strerror(errno));
        return NULL;
      }

      memcpy(path, orig_path, len + 1);
    }

    opts->file_path = path;
    opts->file_srv_mounted = 1;
  }

  return opts;
}

char *make_response(const char *body, const char *content_type) {
  size_t res_size =
      snprintf(NULL, 0, RESPONSE_TEXT_OK, content_type, strlen(body), body) + 1;
  size_t content_size = strlen(body);
  char *response = malloc(res_size);

  if (response == NULL) {
    return NULL;
  }

  snprintf(response, res_size, RESPONSE_TEXT_OK, content_type, content_size,
           body);

  return response;
}

char *build_response(char *request, const server_opts *srv_opts) {
  int serve_files = srv_opts->file_srv_mounted;
  char *headers = strstr(request, "User-Agent");
  char *url = strstr(request, " ");
  url = strtok(url, " ");

  if (url == NULL) {
    return strdup(RESPONSE_NOT_FOUND);
  }

  if (strcmp(url, ROOT_URI) == 0) {
    return strdup(RESPONSE_EMPTY_OK);
  }

  size_t prefix_len = strlen(ECHO_URI);

  char next = url[prefix_len];

  if (strncmp(url, ECHO_URI, strlen(ECHO_URI)) == 0 &&
      (next == SPACE || next == DEL_ASCII)) {

    (void)strtok(url, DELIMITER);

    const char *echoed = strtok(NULL, DELIMITER);

    if (echoed == NULL) {
      return strdup(RESPONSE_EMPTY_OK);
    }

    char *response = make_response(echoed, "text/plain");

    return response;
  }

  if (strcmp(url, USER_AGENT_URI) == 0) {
    char *user_agent_head = strtok(headers, "\n\r");
    int i = 0;

    while (user_agent_head[i] != SPACE) {
      i++;
    }

    char *user_agent = &user_agent_head[i + 1];
    size_t clen = strlen(user_agent);
    user_agent[clen] = '\0';

    char *response = make_response(user_agent, "text/plain");

    return response;
  }

  if (strncmp(url, FILES_URI, strlen(FILES_URI)) == 0 && serve_files) {
    const char *mount_path = srv_opts->file_path;

    (void)strtok(url, DELIMITER);
    const char *filename = strtok(NULL, DELIMITER);

    size_t needed = strlen(mount_path) + strlen(filename) + 1;

    char *file_path = malloc(needed);
    if (file_path == NULL) {
      perror("malloc");
      return strdup(RESPONSE_NOT_FOUND);
    }

    snprintf(file_path, needed, "%s%s", mount_path, filename);

    FILE *fp = fopen(file_path, "r");

    if (fp == NULL) {
      return strdup(RESPONSE_NOT_FOUND);
    }

    fseek(fp, 0, SEEK_END);
    long fsize = ftell(fp);
    size_t len = (size_t)fsize;

    rewind(fp);

    char *data = malloc(len + 1);

    if (data == NULL) {
      printf("Malloc failed: %s \n", strerror(errno));
      return NULL;
    }

    data[len] = '\0';

    fread(data, 1, len, fp);

    char *response = make_response(data, "application/octet-stream");

    fclose(fp);

    return response;
  }

  return strdup(RESPONSE_NOT_FOUND);
}

void *handle_request(void *arg) {
  const request_ctx *req_ctx = (request_ctx *)arg;
  const server_opts *srv_opts = req_ctx->opts;
  int *client_fd_ptr = req_ctx->client_fd;
  int client_fd = *client_fd_ptr;

  printf("Handling request for %d\n", client_fd);
  char request[1024];

  ssize_t bytes_read = recv(client_fd, request, sizeof(request) - 1, 0);
  request[1023] = '\0';

  if (bytes_read < 0) {
    free(client_fd_ptr);
    printf("Read failed");
    return NULL;
  }

  char *response = build_response(request, srv_opts);

  if (response == NULL) {
    printf("Error");
    return NULL;
  }

  send(client_fd, response, strlen(response), 0);
  close(client_fd);
  free(client_fd_ptr);
  free(response);

  return NULL;
}

int main(int argc, char **argv) {
  // Disable output buffering
  setbuf(stdout, NULL);
  setbuf(stderr, NULL);

  server_opts *srv_opts = get_server_opts(argc, argv);

  // You can use print statements as follows for debugging, they'll be visible
  // when running tests.
  printf("Logs from your program will appear here!\n");

  int server_fd;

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

  while (1) {
    socklen_t client_addr_len;
    struct sockaddr_in client_addr;

    printf("Waiting for a client to connect...\n");
    client_addr_len = sizeof(client_addr);

    int client_fd =
        accept(server_fd, (struct sockaddr *)&client_addr, &client_addr_len);

    if (client_fd < 0) {
      printf("Accept failed: %s \n", strerror(errno));
      return 1;
    }
    printf("Client connected\n");

    int *client_fd_ptr = malloc(sizeof(int));

    if (client_fd_ptr == NULL) {
      printf("malloc failed: %s \n", strerror(errno));
      return 1;
    }

    // pass the copied fd
    *client_fd_ptr = client_fd;

    pthread_t tid;

    request_ctx *req_ctx = malloc(sizeof(*req_ctx));

    if (req_ctx == NULL) {
      printf("Malloc failed: %s \n", strerror(errno));
      return 1;
    }

    req_ctx->client_fd = client_fd_ptr;
    req_ctx->opts = srv_opts;

    if (pthread_create(&tid, NULL, handle_request, req_ctx) != 0) {
      cleanup_res(req_ctx);
      printf("Failure: %s \n", strerror(errno));
      return 1;
    } else {
      pthread_detach(tid);
    }
  }

  close(server_fd);

  return 0;
}
