#include <ctype.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/ip.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <zlib.h>

#define MB(x) ((x) << 20)

#define DEL_ASCII 47
#define MAX_BODY_SIZE MB(1)
#define DELIMITER "/"
#define ROOT_URI "/"
#define ECHO_URI "/echo"
#define USER_AGENT_URI "/user-agent"
#define FILES_URI "/files/"
#define HTTP_BAD_REQUEST "HTTP/1.1 400 Bad Request\r\n\r\n"
#define HTTP_PAYLOAD_TOO_LARGE "HTTP/1.1 413 Payload Too Large\r\n\r\n"
#define HTTP_OK_EMPTY "HTTP/1.1 200 OK\r\n\r\n"
#define HTTP_CREATED "HTTP/1.1 201 Created\r\n\r\n"
#define HTTP_OK_COMPRESSED                                                     \
  "HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Encoding: "                  \
  "gzip\r\nContent-Length: "                                                   \
  "%zu\r\n\r\n"
#define HTTP_OK                                                                \
  "HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Length: "                    \
  "%zu\r\n\r\n"
#define HTTP_NOT_FOUND "HTTP/1.1 404 Not Found\r\n\r\n"

typedef struct server_opts {
  char *file_path;
  unsigned int file_srv_mounted : 1;
} server_opts;

typedef struct request_params {
  char *url;
  char *method;
  char *compression;
} request_params;

typedef struct request_body {
  size_t length;
  char *body;
} request_body;

typedef struct request_ctx {
  server_opts *opts;
  int *client_fd;
} request_ctx;

void cleanup_res(request_ctx *req) {
  free(req->client_fd);
  free(req->opts);
  free(req);
}

static char *http_literal(const char *literal, size_t *out_len) {
  char *resp = strdup(literal);
  if (resp == NULL) {
    *out_len = 0;
    return NULL;
  }
  *out_len = strlen(resp);
  return resp;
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

char *make_response(const char *in_body, const char *content_type,
                    const char *compression, size_t *out_len) {
  char should_compress =
      compression != NULL && strcmp(compression, "gzip") == 0;
  const char *fmt = should_compress ? HTTP_OK_COMPRESSED : HTTP_OK;

  size_t content_size = strlen(in_body);
  unsigned char *buf = NULL;

  if (should_compress) {
    z_stream defstream;
    defstream.zalloc = Z_NULL;
    defstream.zfree = Z_NULL;
    defstream.opaque = Z_NULL;

    if (deflateInit2(&defstream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8,
                     Z_DEFAULT_STRATEGY) != Z_OK) {
      return NULL;
    }

    size_t bound = (size_t)deflateBound(&defstream, (uLong)content_size) + 32;
    buf = malloc(bound);

    if (!buf) {
      deflateEnd(&defstream);
      return NULL;
    }

    defstream.next_in = (Bytef *)in_body;
    defstream.avail_in = (uInt)content_size;
    defstream.next_out = buf;
    defstream.avail_out = (uInt)bound;

    int ret = deflate(&defstream, Z_FINISH);
    if (ret != Z_STREAM_END) {
      free(buf);
      deflateEnd(&defstream);
      return NULL;
    }

    content_size = defstream.total_out;
    deflateEnd(&defstream);
  }

  int hdr_len = snprintf(NULL, 0, fmt, content_type, content_size);

  if (hdr_len < 0) {
    return NULL;
  }

  size_t hdr_bytes = (size_t)hdr_len;
  size_t total_bytes = hdr_bytes + content_size;

  char *response = malloc(total_bytes + 1);
  if (response == NULL) {
    free(buf);
    return NULL;
  }

  snprintf(response, hdr_bytes + 1, fmt, content_type, content_size);

  if (should_compress) {
    memcpy(response + hdr_bytes, buf, content_size);
    free(buf);
  } else {
    memcpy(response + hdr_bytes, in_body, content_size);
  }

  response[total_bytes] = '\0';
  *out_len = total_bytes;

  return response;
}

request_body *parse_request_body(const char *raw_req) {
  const char *content_ptr = strstr(raw_req, "Content-Length:");

  if (content_ptr == NULL) {
    return NULL;
  }

  content_ptr += strlen("Content-Length:");

  while (*content_ptr == ' ' || *content_ptr == '\t') {
    content_ptr++;
  }

  size_t end = 0;
  while (content_ptr[end] != '\0' &&
         !isspace((unsigned char)content_ptr[end])) {
    if (!isdigit((unsigned char)content_ptr[end])) {
      return NULL;
    }
    end++;
  }

  char *end_ptr = NULL;

  long parsed_size = strtol(content_ptr, &end_ptr, 10);

  char *body_start = strstr(raw_req, "\r\n\r\n");

  if (body_start == NULL) {
    return NULL;
  }

  body_start += 4;

  size_t body_size = strlen(body_start);

  if (body_size != (size_t)parsed_size) {
    return NULL;
  }

  request_body *req = malloc(sizeof(*req));

  if (req == NULL) {
    printf("Malloc failed: %s \n", strerror(errno));
    return NULL;
  }

  req->body = body_start;
  req->length = (size_t)parsed_size;

  return req;
}

char *parse_encoding(const char *raw_req) {
  if (raw_req == NULL) {
    return NULL;
  }

  char *encoding_ptr = strstr(raw_req, "Accept-Encoding:");
  if (encoding_ptr == NULL) {
    return NULL;
  }

  encoding_ptr += strlen("Accept-Encoding:");
  while (*encoding_ptr == ' ' || *encoding_ptr == '\t') {
    encoding_ptr++;
  }

  size_t line_len = 0;
  while (encoding_ptr[line_len] != '\0' && encoding_ptr[line_len] != '\r' &&
         encoding_ptr[line_len] != '\n') {
    line_len++;
  }

  char *buf = malloc(line_len + 1);
  if (buf == NULL) {
    printf("Malloc failed: %s\n", strerror(errno));
    return NULL;
  }

  memcpy(buf, encoding_ptr, line_len);
  buf[line_len] = '\0';

  const char *result = NULL;
  const char *token = strtok(buf, ",");

  while (token != NULL) {
    while (*token != '\0' && isspace((unsigned char)*token)) {
      token++;
    }

    size_t len = strlen(token);
    while (len > 0 && isspace((unsigned char)token[len - 1])) {
      len--;
    }

    if (len == 4 && strncmp(token, "gzip", 4) == 0) {
      result = "gzip";
      break;
    }

    token = strtok(NULL, ",");
  }

  free(buf);
  return (char *)result;
}

request_params *parse_request_params(const char *raw_req) {
  size_t i = 0;

  while (!isspace(raw_req[i])) {
    i++;
  }

  char *method = malloc(i + 1);

  if (method == NULL) {
    printf("Malloc failed: %s \n", strerror(errno));
    return NULL;
  }

  memcpy(method, raw_req, i);

  method[i] = '\0';

  while (isspace(raw_req[i])) {
    i++;
  }

  size_t start = i;

  while (!isspace(raw_req[i])) {
    i++;
  }

  size_t end = i;

  char *url = malloc(end - start + 1);

  if (url == NULL) {
    free(method);
    printf("Malloc failed: %s \n", strerror(errno));
    return NULL;
  }

  memcpy(url, raw_req + start, end - start);

  url[end - start] = '\0';

  char *encoding = parse_encoding(raw_req);

  request_params *req = malloc(sizeof(*req));

  if (req == NULL) {
    free(method);
    free(url);
    printf("Malloc failed: %s \n", strerror(errno));
    return NULL;
  }

  req->method = method;
  req->url = url;
  req->compression = encoding;

  return req;
}

char *build_response(char *raw_req, const server_opts *srv_opts,
                     size_t *out_len) {
  const int file_srv_mounted = srv_opts->file_srv_mounted;
  const char *mount_path = srv_opts->file_path;

  request_params *req_params = parse_request_params(raw_req);

  if (req_params == NULL) {
    return NULL;
  }

  const char *method = req_params->method;
  char *url = req_params->url;
  const char *compression = req_params->compression;

  if (method == NULL) {
    free(req_params);
    return NULL;
  }

  if (url == NULL) {
    free(req_params);
    return http_literal(HTTP_NOT_FOUND, out_len);
  }

  if (strcmp(url, ROOT_URI) == 0) {
    free(req_params);
    return http_literal(HTTP_OK_EMPTY, out_len);
  }

  size_t prefix_len = strlen(ECHO_URI);

  char next = url[prefix_len];

  if (strncmp(url, ECHO_URI, strlen(ECHO_URI)) == 0 &&
      (isspace(next) || next == DEL_ASCII)) {
    free(req_params);
    (void)strtok(url, DELIMITER);

    const char *echoed = strtok(NULL, DELIMITER);

    if (echoed == NULL) {
      return http_literal(HTTP_OK_EMPTY, out_len);
    }

    char *response = make_response(echoed, "text/plain", compression, out_len);

    return response;
  }

  if (strcmp(url, USER_AGENT_URI) == 0) {
    char *headers = strstr(raw_req, "User-Agent");
    char *user_agent_head = strtok(headers, "\n\r");
    int i = 0;

    while (!isspace(user_agent_head[i])) {
      i++;
    }

    char *user_agent = &user_agent_head[i + 1];
    size_t clen = strlen(user_agent);
    user_agent[clen] = '\0';

    char *response =
        make_response(user_agent, "text/plain", compression, out_len);

    free(req_params);

    return response;
  }

  if (strncmp(url, FILES_URI, strlen(FILES_URI)) == 0 && file_srv_mounted) {
    (void)strtok(url, DELIMITER);
    const char *filename = strtok(NULL, DELIMITER);

    size_t needed = strlen(mount_path) + strlen(filename) + 1;

    char *file_path = malloc(needed);

    if (file_path == NULL) {
      free(req_params);
      printf("Malloc failed: %s \n", strerror(errno));
      return NULL;
    }

    snprintf(file_path, needed, "%s%s", mount_path, filename);

    if (strcmp(method, "GET") == 0) {
      FILE *fp = fopen(file_path, "r");

      if (fp == NULL) {
        free(req_params);
        return http_literal(HTTP_NOT_FOUND, out_len);
      }

      fseek(fp, 0, SEEK_END);
      long fsize = ftell(fp);
      size_t len = (size_t)fsize;

      rewind(fp);

      char *data = malloc(len + 1);

      if (data == NULL) {
        free(req_params);
        fclose(fp);
        printf("Malloc failed: %s \n", strerror(errno));
        return NULL;
      }

      data[len] = '\0';

      fread(data, 1, len, fp);

      char *response =
          make_response(data, "application/octet-stream", compression, out_len);

      fclose(fp);
      free(req_params);
      free(data);

      return response;
    } else if (strcmp(method, "POST") == 0) {
      request_body *req_body = parse_request_body(raw_req);

      if (req_body == NULL) {
        free(req_params);
        return http_literal(HTTP_BAD_REQUEST, out_len);
      }

      const char *body = req_body->body;

      FILE *fp = fopen(file_path, "w+");

      if (fp == NULL) {
        free(req_body);
        free(req_params);
        return http_literal(HTTP_BAD_REQUEST, out_len);
      }

      fwrite(body, 1, req_body->length, fp);
      fclose(fp);
      free(req_params);
      free(req_body);

      return http_literal(HTTP_CREATED, out_len);
    } else {
      free(req_params);
      return http_literal(HTTP_NOT_FOUND, out_len);
    }
  }
  free(req_params);

  return http_literal(HTTP_NOT_FOUND, out_len);
}

void *handle_request(void *arg) {
  const request_ctx *req_ctx = (request_ctx *)arg;
  const server_opts *srv_opts = req_ctx->opts;
  int *client_fd_ptr = req_ctx->client_fd;
  int client_fd = *client_fd_ptr;

  char request[1024];

  ssize_t bytes_read = recv(client_fd, request, sizeof(request) - 1, 0);
  if (bytes_read <= 0) {
    close(client_fd);
    free(client_fd_ptr);
    printf("Read failed");
    return NULL;
  }
  request[bytes_read] = '\0';

  size_t response_len = 0;
  char *response = build_response(request, srv_opts, &response_len);

  if (response == NULL) {
    printf("Response failed: %s \n", strerror(errno));
    return NULL;
  }

  send(client_fd, response, response_len, 0);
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
      printf("malloc failed: %s \n", strerror(errno));
      return 1;
    }

    // pass the copied fd
    *client_fd_ptr = client_fd;

    pthread_t tid;

    request_ctx *req_ctx = malloc(sizeof(*req_ctx));

    if (req_ctx == NULL) {
      free(client_fd_ptr);
      free(srv_opts);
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
