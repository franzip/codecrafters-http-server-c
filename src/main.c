#include "http_parser.h"
#include "http_response.h"
#include "router.h"
#include <errno.h>
#include <netinet/in.h>
#include <netinet/ip.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define MB(x) ((x) << 20)
#define RECV_CHUNK_SIZE 4096
#define MAX_REQUEST_SIZE MB(2)

typedef struct connection_ctx {
  server_opts *opts;
  int *client_fd;
} connection_ctx;

void *handle_connection(void *arg) {
  connection_ctx *conn_ctx = (connection_ctx *)arg;
  const server_opts *srv_opts = conn_ctx->opts;
  int *client_fd_ptr = conn_ctx->client_fd;
  int client_fd = *client_fd_ptr;
  request_body *req_body = NULL;
  request_params *req_params = NULL;
  response *res = NULL;

  size_t cap = RECV_CHUNK_SIZE;
  char *buf = malloc((size_t)cap);

  if (buf == NULL) {
    close(client_fd);
    free(client_fd_ptr);
    free(conn_ctx);
    fprintf(stderr, "Malloc failed\n");
    return NULL;
  }

  size_t len = 0;
  size_t free_bytes = cap - len;
  size_t to_read = free_bytes < RECV_CHUNK_SIZE ? free_bytes : RECV_CHUNK_SIZE;

  while (1) {
    ssize_t bytes_read = recv(client_fd, buf + len, to_read, 0);
    if (bytes_read < 0) {
      printf("Read failed");
      goto cleanup_connection;
    }

    if (bytes_read == 0) {
      goto cleanup_connection;
    }

    len += (size_t)bytes_read;

    ssize_t header_end_idx = find_header_end(buf, len);

    // if no headers delimiter found, skip to recv for new TCP frame
    if (header_end_idx != -1) {
      size_t header_end = (size_t)header_end_idx;

      if (req_body != NULL) {
        clean_req_body(req_body);
        req_body = NULL;
      }

      req_body = parse_buffered_request_body(buf, len, header_end);

      if (req_body == NULL) {
        goto cleanup_connection;
      }

      // if current frame does not contain whole body, skip to recv
      if (!req_body->partial) {
        size_t req_len = header_end + 4 + req_body->length;
        req_params = parse_buffered_request_params(buf, req_len, header_end);

        if (req_params == NULL) {
          goto cleanup_connection;
        }

        unsigned int close_connection = req_params->close_connection;

        res = handle_request(req_body, req_params, srv_opts);

        clean_req_body(req_body);
        req_body = NULL;

        if (res != NULL) {
          send(client_fd, res->content, res->size, 0);
          clean_response(res);
          res = NULL;
          if (close_connection) {
            clean_req_param(req_params);
            req_params = NULL;
            goto cleanup_connection;
          }
        }

        clean_req_param(req_params);
        req_params = NULL;

        size_t leftover = len - req_len;

        if (leftover > 0) {
          memmove(buf, buf + req_len, leftover);
        }

        len = leftover;
      }
    }

    free_bytes = cap - len;

    // buffer is full
    if (free_bytes == 0) {
      if (cap >= MAX_REQUEST_SIZE) {
        goto cleanup_connection;
      }

      size_t next_cap = cap * 2;

      if (next_cap >= MAX_REQUEST_SIZE) {
        next_cap = MAX_REQUEST_SIZE;
      }

      char *grown = realloc(buf, next_cap);
      if (!grown) {
        goto cleanup_connection;
      }

      buf = grown;
      cap = next_cap;
      free_bytes = cap - len;
    }

    to_read = free_bytes < RECV_CHUNK_SIZE ? free_bytes : RECV_CHUNK_SIZE;
  }

cleanup_connection:
  if (req_body != NULL) {
    clean_req_body(req_body);
  }
  if (req_params != NULL) {
    clean_req_param(req_params);
  }
  if (res != NULL) {
    clean_response(res);
  }
  close(client_fd);
  free(client_fd_ptr);
  free(conn_ctx);
  free(buf);
  return NULL;
}

int main(int argc, char **argv) {
  // Disable output buffering
  setbuf(stdout, NULL);
  setbuf(stderr, NULL);

  server_opts *srv_opts = get_server_opts(argc, argv);

  if (srv_opts == NULL) {
    free(srv_opts);
    return 1;
  }

  // You can use print statements as follows for debugging, they'll be
  // visible when running tests.
  printf("Logs from your program will appear here!\n");

  int server_fd;

  server_fd = socket(AF_INET, SOCK_STREAM, 0);
  if (server_fd == -1) {
    free(srv_opts);
    printf("Socket creation failed: %s...\n", strerror(errno));
    return 1;
  }

  // Since the tester restarts your program quite often, setting SO_REUSEADDR
  // ensures that we don't run into 'Address already in use' errors
  int reuse = 1;
  if (setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) <
      0) {
    free(srv_opts);
    printf("SO_REUSEADDR failed: %s \n", strerror(errno));
    return 1;
  }

  struct sockaddr_in serv_addr = {
      .sin_family = AF_INET,
      .sin_port = htons(4221),
      .sin_addr = {htonl(INADDR_ANY)},
  };

  if (bind(server_fd, (struct sockaddr *)&serv_addr, sizeof(serv_addr)) != 0) {
    free(srv_opts);
    printf("Bind failed: %s \n", strerror(errno));
    return 1;
  }

  int connection_backlog = 5;
  if (listen(server_fd, connection_backlog) != 0) {
    free(srv_opts);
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
      free(srv_opts);
      printf("Accept failed: %s \n", strerror(errno));
      return 1;
    }
    printf("Client connected\n");

    int *client_fd_ptr = malloc(sizeof(int));

    if (client_fd_ptr == NULL) {
      free(srv_opts);
      fprintf(stderr, "Malloc failed\n");
      return 1;
    }

    // pass the copied fd
    *client_fd_ptr = client_fd;

    pthread_t tid;

    connection_ctx *conn_ctx = malloc(sizeof(*conn_ctx));

    if (conn_ctx == NULL) {
      free(client_fd_ptr);
      free(srv_opts);
      fprintf(stderr, "Malloc failed\n");
      return 1;
    }

    conn_ctx->client_fd = client_fd_ptr;
    conn_ctx->opts = srv_opts;

    if (pthread_create(&tid, NULL, handle_connection, conn_ctx) != 0) {
      printf("Failure: %s \n", strerror(errno));
      free(conn_ctx);
      free(client_fd_ptr);
      return 1;
    } else {
      pthread_detach(tid);
    }
  }

  close(server_fd);

  return 0;
}
