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

#define FWD_SLASH_ASCII 47
#define RECV_CHUNK_SIZE 4096
#define MAX_REQUEST_SIZE MB(2)
#define DELIMITER "/"
#define ROOT_URI "/"
#define ECHO_URI "/echo"
#define USER_AGENT_URI "/user-agent"
#define FILES_URI "/files/"
#define HTTP_OK "200 OK"
#define HTTP_NOT_FOUND "404 Not Found"
#define HTTP_BAD_REQUEST "400 Bad Request"
#define HTTP_CREATED "201 Created"
#define MIME_TEXT "text/plain"
#define MIME_OCTET "application/octet-stream"

typedef struct server_opts {
  char *file_path;
  unsigned int file_srv_mounted : 1;
} server_opts;

typedef struct response {
  char *content;
  size_t size;
} response;

typedef struct request_params {
  char *url;
  char *method;
  char *compression;
  char *user_agent;
  unsigned int close_connection : 1;
} request_params;

typedef struct request_body {
  size_t length;
  char *body;
  unsigned int partial : 1;
} request_body;

typedef struct connection_ctx {
  server_opts *opts;
  int *client_fd;
} connection_ctx;

void clean_response(response *res) {
  free(res->content);
  free(res);
}

void clean_req_param(request_params *req_params) {
  free(req_params->compression);
  free(req_params->method);
  free(req_params->url);
  free(req_params->user_agent);
  free(req_params);
}

void clean_req_body(request_body *req_body) {
  free(req_body->body);
  free(req_body);
}

// Returns starting index of "\r\n\r\n" in buf[0 .. len), or -1 if not found.
ssize_t find_header_end(const char *buf, size_t len) {
  if (len < 4) {
    return -1;
  }
  for (size_t i = 0; i <= len - 4; i++) {
    if (buf[i] == '\r' && buf[i + 1] == '\n' && buf[i + 2] == '\r' &&
        buf[i + 3] == '\n') {
      return (ssize_t)i;
    }
  }
  return -1;
}

char match_root_endpoint(const char *url) { return strcmp(url, ROOT_URI) == 0; }
char match_echo_endpoint(const char *url) {
  size_t prefix_len = strlen(ECHO_URI);
  if (strncmp(url, ECHO_URI, prefix_len) != 0) {
    return 0;
  }

  unsigned char next = (unsigned char)url[prefix_len];
  return (next != '\0' && isspace(next)) || next == FWD_SLASH_ASCII;
}

char match_user_agent_endpoint(const char *url) {
  return strcmp(url, USER_AGENT_URI) == 0;
}

char match_file_srv_endpoint(const char *url, unsigned int file_srv_mounted) {
  return strncmp(url, FILES_URI, strlen(FILES_URI)) == 0 && file_srv_mounted;
}

response *http_literal(const char *resp_literal) {
  char *resp = strdup(resp_literal);
  if (resp == NULL) {
    return NULL;
  }

  response *res = malloc(sizeof(*res));

  if (res == NULL) {
    free(resp);
    return NULL;
  }

  res->content = resp;
  res->size = strlen(resp);
  return res;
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
        fprintf(stderr, "Malloc failed\n");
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
        fprintf(stderr, "Malloc failed\n");
        return NULL;
      }

      memcpy(path, orig_path, len + 1);
    }

    opts->file_path = path;
    opts->file_srv_mounted = 1;
  }

  return opts;
}

response *make_response(const char *in_body, const char *status_code,
                        const char *mime_type, const char *compression,
                        unsigned int close_connection) {
  response *res = malloc(sizeof(*res));
  size_t content_size = (in_body != NULL) ? strlen(in_body) : 0;
  unsigned int has_content = content_size > 0;

  char should_compress =
      compression != NULL && strcmp(compression, "gzip") == 0;

  unsigned char *buf = NULL;

  if (has_content && should_compress) {
    z_stream defstream;
    defstream.zalloc = Z_NULL;
    defstream.zfree = Z_NULL;
    defstream.opaque = Z_NULL;

    if (deflateInit2(&defstream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8,
                     Z_DEFAULT_STRATEGY) != Z_OK) {
      free(res);
      return NULL;
    }

    size_t bound = (size_t)deflateBound(&defstream, (uLong)content_size) + 32;
    buf = malloc(bound);

    if (buf == NULL) {
      deflateEnd(&defstream);
      free(res);
      return NULL;
    }

    defstream.next_in = (Bytef *)in_body;
    defstream.avail_in = (uInt)content_size;
    defstream.next_out = buf;
    defstream.avail_out = (uInt)bound;

    int ret = deflate(&defstream, Z_FINISH);
    if (ret != Z_STREAM_END) {
      free(buf);
      free(res);
      deflateEnd(&defstream);
      return NULL;
    }

    content_size = defstream.total_out;
    deflateEnd(&defstream);
  }

  char *headers = NULL;
  size_t headers_len = 0;
  FILE *out = open_memstream(&headers, &headers_len);

  if (out == NULL) {
    free(res);
    free(buf);
    return NULL;
  }

  fprintf(out, "HTTP/1.1 %s\r\n", status_code);

  if (has_content) {
    mime_type &&fprintf(out, "Content-Type: %s\r\n", mime_type);
    should_compress &&fprintf(out, "Content-Encoding: gzip\r\n");
    fprintf(out, "Content-Length: %zu\r\n", content_size);
  }

  if (close_connection) {
    fprintf(out, "Connection: close\r\n");
  }

  fprintf(out, "\r\n");

  if (fclose(out) != 0) {
    free(headers);
    free(res);
    free(buf);
    return NULL;
  }

  size_t hdr_bytes = (size_t)headers_len;
  size_t total_bytes = hdr_bytes + content_size;

  char *response = malloc(total_bytes + 1);

  if (response == NULL) {
    free(buf);
    free(headers);
    free(res);
    return NULL;
  }

  memcpy(response, headers, headers_len);
  free(headers);

  if (has_content && should_compress) {
    memcpy(response + hdr_bytes, buf, content_size);
    free(buf);
  } else {
    memcpy(response + hdr_bytes, in_body, content_size);
  }

  response[total_bytes] = '\0';
  res->content = response;
  res->size = total_bytes;

  return res;
}

request_body *parse_buffered_request_body(char *buf_req, size_t len,
                                          size_t header_end) {
  request_body *result = malloc(sizeof(*result));
  if (result == NULL) {
    fprintf(stderr, "Malloc failed\n");
    return NULL;
  }

  result->length = 0;
  result->partial = 0;
  result->body = NULL;

  char saved = buf_req[header_end];
  buf_req[header_end] = '\0';

  char *content_ptr = strstr(buf_req, "Content-Length:");

  buf_req[header_end] = saved;

  if (content_ptr == NULL) {
    return result;
  }

  content_ptr += strlen("Content-Length:");

  while (*content_ptr == ' ' || *content_ptr == '\t') {
    content_ptr++;
  }

  size_t end = 0;

  while (content_ptr[end] != '\0' &&
         !isspace((unsigned char)content_ptr[end])) {
    // non-numerical value for the header
    if (!isdigit((unsigned char)content_ptr[end])) {
      free(result);
      return NULL;
    }
    end++;
  }

  char *end_ptr = NULL;

  // the actual numerical value for the header
  long parsed_size = strtol(content_ptr, &end_ptr, 10);

  if (parsed_size < 0) {
    free(result);
    return NULL;
  }

  result->length = (size_t)parsed_size;

  // skip \r\n\r\n
  size_t body_offset = header_end + 4;

  // current TCP frame does not contain the whole body
  if (body_offset + (size_t)parsed_size > len) {
    result->partial = 1;
    return result;
  }

  if (parsed_size > 0) {
    char *req_body = malloc((size_t)parsed_size);
    if (req_body == NULL) {
      free(result);
      return NULL;
    }
    memcpy(req_body, buf_req + body_offset, (size_t)parsed_size);
    result->body = req_body;
  } else {
    result->body = NULL;
  }

  return result;
}

unsigned int should_close_connection(char *req_buf, size_t header_end) {
  if (req_buf == NULL) {
    return 1;
  }

  char saved = req_buf[header_end];
  req_buf[header_end] = '\0';

  char *conn_opt_ptr = strstr(req_buf, "Connection:");

  req_buf[header_end] = saved;

  if (conn_opt_ptr == NULL) {
    return 0;
  }

  conn_opt_ptr += strlen("Connection:");

  while (*conn_opt_ptr == ' ' || *conn_opt_ptr == '\t') {
    conn_opt_ptr++;
  }

  const char *close = "close";
  size_t i = 0;

  while (conn_opt_ptr[i] != '\0' && close[i] != '\0' &&
         !isspace((unsigned char)conn_opt_ptr[i])) {
    if (conn_opt_ptr[i] != close[i]) {
      return 0;
    }
    i++;
  }

  return 1;
}

char *parse_encoding(char *req_buf, size_t req_len, size_t header_end) {
  if (req_buf == NULL) {
    return NULL;
  }

  char saved = req_buf[header_end];
  req_buf[header_end] = '\0';

  char *encoding_ptr = strstr(req_buf, "Accept-Encoding:");

  req_buf[header_end] = saved;
  if (encoding_ptr == NULL) {
    return NULL;
  }

  encoding_ptr += strlen("Accept-Encoding:");
  while (*encoding_ptr == ' ' || *encoding_ptr == '\t') {
    encoding_ptr++;
  }

  size_t rem_len = (size_t)((req_buf + req_len) - encoding_ptr);
  size_t line_len = 0;
  while (line_len < rem_len && encoding_ptr[line_len] != '\0' &&
         encoding_ptr[line_len] != '\r' && encoding_ptr[line_len] != '\n') {
    line_len++;
  }

  char *buf = malloc(line_len + 1);
  if (buf == NULL) {
    fprintf(stderr, "Malloc failed\n");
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
      result = strdup("gzip");
      break;
    }

    token = strtok(NULL, ",");
  }

  free(buf);
  return (char *)result;
}

char *parse_user_agent(char *req_buf, size_t header_end) {
  if (req_buf == NULL || header_end == 0) {
    return NULL;
  }

  char saved = req_buf[header_end];
  req_buf[header_end] = '\0';
  char *headers = strstr(req_buf, "User-Agent:");
  req_buf[header_end] = saved;

  if (headers == NULL) {
    return NULL;
  }

  const char *ptr = headers + strlen("User-Agent:");
  const char *limit = req_buf + header_end;

  while (ptr < limit && (*ptr == ' ' || *ptr == '\t')) {
    ptr++;
  }

  const char *end = ptr;

  while (end < limit && *end != '\r' && *end != '\n') {
    end++;
  }

  size_t len = (size_t)(end - ptr);
  char *header = malloc(len + 1);
  if (header == NULL) {
    return NULL;
  }

  memcpy(header, ptr, len);
  header[len] = '\0';
  return header;
}

request_params *parse_buffered_request_params(char *req_buf, size_t req_len,
                                              size_t header_end) {
  size_t i = 0;

  while (i < req_len && !isspace((unsigned char)req_buf[i])) {
    i++;
  }

  if (i == 0 || i == req_len) {
    return NULL;
  }

  char *method = malloc(i + 1);

  if (method == NULL) {
    fprintf(stderr, "Malloc failed\n");
    return NULL;
  }

  memcpy(method, req_buf, i);

  method[i] = '\0';

  while (i < req_len && isspace((unsigned char)req_buf[i])) {
    i++;
  }

  size_t start = i;

  while (i < req_len && !isspace((unsigned char)req_buf[i])) {
    i++;
  }

  if (i == start || i == req_len) {
    free(method);
    return NULL;
  }

  size_t end = i;

  char *url = malloc(end - start + 1);

  if (url == NULL) {
    free(method);
    fprintf(stderr, "Malloc failed\n");
    return NULL;
  }

  memcpy(url, req_buf + start, end - start);

  url[end - start] = '\0';

  char *encoding = parse_encoding(req_buf, req_len, header_end);

  char *user_agent = parse_user_agent(req_buf, header_end);

  unsigned int close_connection = should_close_connection(req_buf, header_end);

  request_params *req = malloc(sizeof(*req));

  if (req == NULL) {
    free(method);
    free(url);
    free(user_agent);
    fprintf(stderr, "Malloc failed\n");
    return NULL;
  }

  req->method = method;
  req->url = url;
  req->compression = encoding;
  req->user_agent = user_agent;
  req->close_connection = close_connection;

  return req;
}

response *handle_request(const request_body *req_body,
                         request_params *req_params,
                         const server_opts *srv_opts) {
  const char *method = req_params->method;
  char *url = req_params->url;
  const char *compression = req_params->compression;
  unsigned int close_connection = req_params->close_connection;

  if (method == NULL) {
    return NULL;
  }

  if (url == NULL) {
    return make_response("", HTTP_NOT_FOUND, MIME_TEXT, compression,
                         close_connection);
  }

  if (match_root_endpoint(url)) {
    return make_response("", HTTP_OK, MIME_TEXT, compression, close_connection);
  }

  if (match_echo_endpoint(url)) {
    (void)strtok(url, DELIMITER);

    const char *echoed = strtok(NULL, DELIMITER);

    if (echoed == NULL) {
      return http_literal(HTTP_OK);
    }

    return make_response(echoed, HTTP_OK, MIME_TEXT, compression,
                         close_connection);
  }

  if (match_user_agent_endpoint(url)) {
    const char *user_agent =
        req_params->user_agent != NULL ? req_params->user_agent : "";

    return make_response(user_agent, HTTP_OK, MIME_TEXT, compression,
                         close_connection);
  }

  if (match_file_srv_endpoint(url, srv_opts->file_srv_mounted)) {
    (void)strtok(url, DELIMITER);
    const char *filename = strtok(NULL, DELIMITER);

    if (filename == NULL) {
      return make_response("", HTTP_NOT_FOUND, MIME_TEXT, compression,
                           close_connection);
    }

    const char *mount_path = srv_opts->file_path;

    size_t needed = strlen(mount_path) + strlen(filename) + 1;

    char *full_path = malloc(needed);

    if (full_path == NULL) {
      fprintf(stderr, "Malloc failed\n");
      return NULL;
    }

    snprintf(full_path, needed, "%s%s", mount_path, filename);

    printf("method: %s", method);
    if (strcmp(method, "GET") == 0) {
      FILE *fp = fopen(full_path, "r");

      if (fp == NULL) {
        free(full_path);

        return make_response("", HTTP_NOT_FOUND, MIME_TEXT, compression,
                             close_connection);
      }

      if (fseek(fp, 0, SEEK_END) != 0) {
        free(full_path);
        fclose(fp);
        return make_response("", HTTP_NOT_FOUND, MIME_TEXT, compression,
                             close_connection);
      }

      long fsize = ftell(fp);

      if (fsize < 0) {
        free(full_path);
        fclose(fp);
        return make_response("", HTTP_NOT_FOUND, MIME_TEXT, compression,
                             close_connection);
      }

      size_t len = (size_t)fsize;

      rewind(fp);

      char *data = malloc(len + 1);

      if (data == NULL) {
        free(full_path);
        fclose(fp);
        fprintf(stderr, "Malloc failed\n");
        return NULL;
      }

      size_t nread = len > 0 ? fread(data, 1, len, fp) : 0;
      data[nread] = '\0';

      response *res = make_response(data, HTTP_OK, MIME_OCTET, compression,
                                    close_connection);

      fclose(fp);
      free(full_path);
      free(data);
      return res;
    } else if (strcmp(method, "POST") == 0) {
      if (req_body == NULL) {
        free(full_path);
        return make_response("", HTTP_BAD_REQUEST, MIME_TEXT, compression,
                             close_connection);
      }

      const char *body = req_body->body;

      FILE *fp = fopen(full_path, "w+");

      if (fp == NULL) {
        free(full_path);
        return make_response("", HTTP_BAD_REQUEST, MIME_TEXT, compression,
                             close_connection);
      }

      fwrite(body, 1, req_body->length, fp);
      fclose(fp);
      free(full_path);
      return make_response("", HTTP_CREATED, MIME_TEXT, compression,
                           close_connection);
    } else {
      free(full_path);
      return make_response("", HTTP_NOT_FOUND, MIME_TEXT, compression,
                           close_connection);
    }
  }

  return make_response("", HTTP_NOT_FOUND, MIME_TEXT, compression,
                       close_connection);
}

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
