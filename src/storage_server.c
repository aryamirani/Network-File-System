#include "../include/common.h"
#include "../include/sentence_parser.h"

// File locking functions using fcntl
static int lock_file(int fd) {
    struct flock fl;
    memset(&fl, 0, sizeof(fl));
    fl.l_type = F_WRLCK;
    fl.l_whence = SEEK_SET;
    return fcntl(fd, F_SETLK, &fl);
}

static int try_lock_file(int fd) {
    struct flock fl;
    memset(&fl, 0, sizeof(fl));
    fl.l_type = F_WRLCK;
    fl.l_whence = SEEK_SET;
    // Use F_GETLK to check if we can get the lock without blocking
    struct flock fl_check = fl;
    if (fcntl(fd, F_GETLK, &fl_check) == -1) {
        return -1;
    }
    if (fl_check.l_type != F_UNLCK) {
        return -1; // Lock is held by someone else
    }
    // Try to get the lock non-blocking
    return fcntl(fd, F_SETLK, &fl);
}

static int unlock_file(int fd) {
    struct flock fl;
    memset(&fl, 0, sizeof(fl));
    fl.l_type = F_UNLCK;
    fl.l_whence = SEEK_SET;
    return fcntl(fd, F_SETLK, &fl);
}
#include <signal.h>
#include <fcntl.h>
#include <ctype.h>

#define SS_CLIENT_PORT 7000
#define SS_ID "SS1"

int client_server_socket = -1;
int running = 1;
pthread_mutex_t file_mutex;

void cleanup_ss() {
    running = 0;
    if (client_server_socket >= 0) {
        close(client_server_socket);
    }
    pthread_mutex_destroy(&file_mutex);
    log_message("STORAGE_SERVER", "INFO", "Storage Server shutdown complete");
}

void signal_handler_ss(int signum) {
    log_message("STORAGE_SERVER", "INFO", "Received signal %d, shutting down...", signum);
    cleanup_ss();
    exit(0);
}

void register_with_nm() {
    int nm_socket = socket(AF_INET, SOCK_STREAM, 0);
    if (nm_socket < 0) {
        log_message("STORAGE_SERVER", "ERROR", "Failed to create socket for NM");
        return;
    }
    
    struct sockaddr_in nm_addr;
    memset(&nm_addr, 0, sizeof(nm_addr));
    nm_addr.sin_family = AF_INET;
    nm_addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    nm_addr.sin_port = htons(NM_PORT);
    
    if (connect(nm_socket, (struct sockaddr*)&nm_addr, sizeof(nm_addr)) < 0) {
        log_message("STORAGE_SERVER", "ERROR", "Failed to connect to NM: %s", strerror(errno));
        close(nm_socket);
        return;
    }
    
    Message msg;
    memset(&msg, 0, sizeof(Message));
    msg.msg_type = MSG_REGISTER_SS;
    snprintf(msg.data, BUFFER_SIZE, "%s|127.0.0.1|%d|%d", SS_ID, 6000, SS_CLIENT_PORT);
    
    send_message(nm_socket, &msg);
    
    Message response;
    if (receive_message(nm_socket, &response) >= 0) {
        log_message("STORAGE_SERVER", "INFO", "Registered with NM: %s", response.data);
    }
    
    close(nm_socket);
}

// Heartbeat thread to keep connection alive with name server
void* heartbeat_thread(void* arg) {
    (void)arg;
    
    while (running) {
        sleep(10);  // Send heartbeat every 10 seconds
        
        if (!running) break;
        
        int nm_socket = socket(AF_INET, SOCK_STREAM, 0);
        if (nm_socket < 0) {
            log_message("STORAGE_SERVER", "ERROR", "Heartbeat: Failed to create socket");
            continue;
        }
        
        struct sockaddr_in nm_addr;
        memset(&nm_addr, 0, sizeof(nm_addr));
        nm_addr.sin_family = AF_INET;
        nm_addr.sin_addr.s_addr = inet_addr("127.0.0.1");
        nm_addr.sin_port = htons(NM_PORT);
        
        if (connect(nm_socket, (struct sockaddr*)&nm_addr, sizeof(nm_addr)) < 0) {
            log_message("STORAGE_SERVER", "ERROR", "Heartbeat: Failed to connect to NM");
            close(nm_socket);
            continue;
        }
        
        // Re-register (acts as heartbeat)
        Message msg;
        memset(&msg, 0, sizeof(Message));
        msg.msg_type = MSG_REGISTER_SS;
        snprintf(msg.data, BUFFER_SIZE, "%s|127.0.0.1|%d|%d", SS_ID, 6000, SS_CLIENT_PORT);
        
        send_message(nm_socket, &msg);
        
        Message response;
        receive_message(nm_socket, &response);
        
        close(nm_socket);
    }
    
    return NULL;
}

int load_file_content(const char* filename, char* content, int max_len) {
    if (!filename || !content || max_len <= 0) {
        fprintf(stderr, "Invalid parameters to load_file_content\n");
        return -1;
    }
    
    char filepath[MAX_PATH];
    snprintf(filepath, MAX_PATH, "data/files/%s", filename);
    
    // First check if file exists and is readable
    if (access(filepath, R_OK) != 0) {
        fprintf(stderr, "File %s does not exist or is not readable: %s\n", filepath, strerror(errno));
        return -1;
    }
    
    // Open the file
    int fd = open(filepath, O_RDONLY);
    if (fd == -1) {
        fprintf(stderr, "Failed to open %s: %s\n", filepath, strerror(errno));
        return -1;
    }
    
    // Read the content directly using read() instead of FILE* to avoid locking issues
    ssize_t bytes_read = read(fd, content, max_len - 1);
    if (bytes_read < 0) {
        fprintf(stderr, "Failed to read from %s: %s\n", filepath, strerror(errno));
        close(fd);
        return -1;
    }
    
    content[bytes_read] = '\0';
    close(fd);
    
    return (int)bytes_read;
}

int save_file_content(const char* filename, const char* content) {
    if (!filename || !content) {
        return -1;
    }
    
    char filepath[MAX_PATH];
    snprintf(filepath, MAX_PATH, "data/files/%s", filename);
    
    // Create the data/files directory if it doesn't exist
    char dirpath[MAX_PATH];
    snprintf(dirpath, MAX_PATH, "data/files");
    mkdir(dirpath, 0777);
    
    // Use open() with O_CREAT | O_WRONLY | O_TRUNC to ensure we can write
    int fd = open(filepath, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd == -1) {
        return -1;
    }
    
    // Get an exclusive lock on the file
    if (lock_file(fd) == -1) {
        close(fd);
        return -1;
    }
    
    // Write the content
    ssize_t bytes_written = write(fd, content, strlen(content));
    
    // Ensure all data is written to disk
    fsync(fd);
    
    // Release the lock and close the file
    unlock_file(fd);
    close(fd);
    
    return (bytes_written < 0) ? -1 : 0;
}

// Load entire file content into dynamically allocated string
char* load_file(const char* filename) {
    char filepath[MAX_PATH];
    snprintf(filepath, MAX_PATH, "data/files/%s", filename);
    
    FILE* fp = fopen(filepath, "r");
    if (!fp) {
        return NULL;
    }
    
    fseek(fp, 0, SEEK_END);
    long size = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    
    char* content = (char*)malloc(size + 1);
    if (!content) {
        fclose(fp);
        return NULL;
    }
    
    size_t bytes = fread(content, 1, size, fp);
    content[bytes] = '\0';
    fclose(fp);
    
    return content;
}

// Save content to file
int save_file(const char* filename, const char* content) {
    char filepath[MAX_PATH];
    snprintf(filepath, MAX_PATH, "data/files/%s", filename);
    
    FILE* fp = fopen(filepath, "w");
    if (!fp) {
        return -1;
    }
    
    fputs(content, fp);
    fclose(fp);
    return 0;
}

int load_metadata(const char* filename, FileInfo* info, ACLEntry acl[], int* acl_count) {
    char metapath[MAX_PATH];
    snprintf(metapath, MAX_PATH, "data/metadata/%s.meta", filename);
    
    FILE* fp = fopen(metapath, "r");
    if (!fp) {
        return -1;
    }
    
    char line[512];
    *acl_count = 0;
    
    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, "owner:", 6) == 0) {
            sscanf(line + 6, "%s", info->owner);
        } else if (strncmp(line, "created:", 8) == 0) {
            sscanf(line + 8, "%ld", &info->created);
        } else if (strncmp(line, "modified:", 9) == 0) {
            sscanf(line + 9, "%ld", &info->modified);
        } else if (strncmp(line, "accessed:", 9) == 0) {
            sscanf(line + 9, "%ld", &info->accessed);
        } else if (strncmp(line, "accessed_by:", 12) == 0) {
            sscanf(line + 12, "%s", info->last_accessed_by);
        } else if (strncmp(line, "words:", 6) == 0) {
            sscanf(line + 6, "%d", &info->word_count);
        } else if (strncmp(line, "chars:", 6) == 0) {
            sscanf(line + 6, "%d", &info->char_count);
        } else if (strncmp(line, "acl:", 4) == 0) {
            char username[MAX_USERNAME];
            char perm;
            if (sscanf(line + 4, "%[^:]:%c", username, &perm) == 2) {
                strncpy(acl[*acl_count].username, username, MAX_USERNAME - 1);
                acl[*acl_count].permission = (perm == 'W') ? PERM_WRITE : PERM_READ;
                (*acl_count)++;
            }
        }
    }
    
    fclose(fp);
    return 0;
}

int save_metadata(const char* filename, FileInfo* info, ACLEntry acl[], int acl_count) {
    char metapath[MAX_PATH];
    snprintf(metapath, MAX_PATH, "data/metadata/%s.meta", filename);
    
    FILE* fp = fopen(metapath, "w");
    if (!fp) {
        return -1;
    }
    
    fprintf(fp, "owner:%s\n", info->owner);
    fprintf(fp, "created:%ld\n", info->created);
    fprintf(fp, "modified:%ld\n", info->modified);
    fprintf(fp, "accessed:%ld\n", info->accessed);
    fprintf(fp, "accessed_by:%s\n", info->last_accessed_by);
    fprintf(fp, "words:%d\n", info->word_count);
    fprintf(fp, "chars:%d\n", info->char_count);
    
    for (int i = 0; i < acl_count; i++) {
        fprintf(fp, "acl:%s:%c\n", acl[i].username,
                acl[i].permission == PERM_WRITE ? 'W' : 'R');
    }
    
    fclose(fp);
    return 0;
}

int check_access(const char* filename, const char* username, int required_perm) {
    FileInfo info;
    ACLEntry acl[MAX_ACL_ENTRIES];
    int acl_count = 0;
    
    if (load_metadata(filename, &info, acl, &acl_count) < 0) {
        return 0;
    }
    
    // Owner always has full access
    if (strcmp(info.owner, username) == 0) {
        return 1;
    }
    
    // Check ACL
    for (int i = 0; i < acl_count; i++) {
        if (strcmp(acl[i].username, username) == 0) {
            if (required_perm == PERM_READ) {
                return acl[i].permission >= PERM_READ;
            } else if (required_perm == PERM_WRITE) {
                return acl[i].permission == PERM_WRITE;
            }
        }
    }
    
    return 0;
}

void handle_create_file(Message* msg, Message* response) {
    pthread_mutex_lock(&file_mutex);
    
    char filepath[MAX_PATH];
    snprintf(filepath, sizeof(filepath), "data/files/%s", msg->filename);
    
    // Create parent directories if they don't exist
    char* last_slash = strrchr(filepath, '/');
    if (last_slash) {
        *last_slash = '\0'; // Temporarily truncate at last slash
        if (access(filepath, F_OK) != 0) {
            if (mkdir(filepath, 0755) != 0 && errno != EEXIST) {
                response->error_code = ERR_INTERNAL;
                snprintf(response->data, BUFFER_SIZE, "Failed to create directory: %s", strerror(errno));
                pthread_mutex_unlock(&file_mutex);
                return;
            }
        }
        *last_slash = '/'; // Restore the path
    }
    
    // Check if file exists
    if (access(filepath, F_OK) == 0) {
        response->error_code = ERR_FILE_EXISTS;
        snprintf(response->data, BUFFER_SIZE, "File already exists");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Create empty file
    FILE* fp = fopen(filepath, "w");
    if (!fp) {
        response->error_code = ERR_INTERNAL;
        snprintf(response->data, BUFFER_SIZE, "Failed to create file");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    fclose(fp);
    
    // Create metadata
    FileInfo info;
    strncpy(info.filename, msg->filename, MAX_FILENAME - 1);
    strncpy(info.owner, msg->username, MAX_USERNAME - 1);
    info.created = time(NULL);
    info.modified = info.created;
    info.accessed = info.created;
    strncpy(info.last_accessed_by, msg->username, MAX_USERNAME - 1);
    info.word_count = 0;
    info.char_count = 0;
    
    ACLEntry acl[MAX_ACL_ENTRIES];
    int acl_count = 0;
    
    save_metadata(msg->filename, &info, acl, acl_count);
    
    response->error_code = SUCCESS;
    snprintf(response->data, BUFFER_SIZE, "File %s created", msg->filename);
    
    log_message("STORAGE_SERVER", "INFO", "File created: %s by %s", msg->filename, msg->username);
    
    pthread_mutex_unlock(&file_mutex);
}

void handle_read_file(Message* msg, Message* response) {
    pthread_mutex_lock(&file_mutex);
    
    if (!check_access(msg->filename, msg->username, PERM_READ)) {
        response->error_code = ERR_UNAUTHORIZED;
        snprintf(response->data, BUFFER_SIZE, "No read access to file '%s'", msg->filename);
        log_message("STORAGE_SERVER", "WARN", "Access denied reading %s (user: %s)", 
                   msg->filename, msg->username);
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Load file content
    char content[BUFFER_SIZE];
    int content_len = load_file_content(msg->filename, content, BUFFER_SIZE);
    if (content_len < 0) {
        response->error_code = ERR_FILE_NOT_FOUND;
        snprintf(response->data, BUFFER_SIZE, "File '%s' not found or cannot be read", msg->filename);
        log_message("STORAGE_SERVER", "ERROR", "Failed to read file %s (user: %s)", 
                   msg->filename, msg->username);
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Update last accessed time
    FileInfo info;
    ACLEntry acl[MAX_ACL_ENTRIES];
    int acl_count = 0;
    
    if (load_metadata(msg->filename, &info, acl, &acl_count) == 0) {
        info.accessed = time(NULL);
        strncpy(info.last_accessed_by, msg->username, MAX_USERNAME - 1);
        save_metadata(msg->filename, &info, acl, acl_count);
    } else {
        log_message("STORAGE_SERVER", "WARN", "Failed to update metadata for %s", msg->filename);
    }
    
    response->error_code = SUCCESS;
    strncpy(response->data, content, BUFFER_SIZE - 1);
    response->data_len = strlen(content);
    
    log_message("STORAGE_SERVER", "INFO", "File read: %s (user: %s, size: %d)", 
               msg->filename, msg->username, content_len);
    
    pthread_mutex_unlock(&file_mutex);
}

void handle_validate_sentence(Message* msg, Message* response) {
    pthread_mutex_lock(&file_mutex);
    
    int sentence_index;
    sscanf(msg->data, "%d", &sentence_index);
    
    // Get file path
    char file_path[MAX_PATH];
    snprintf(file_path, sizeof(file_path), "data/files/%s", msg->filename);
    
    // Check if file exists
    FILE* file = fopen(file_path, "r");
    if (!file) {
        response->error_code = ERR_FILE_NOT_FOUND;
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Read file content
    char content[BUFFER_SIZE];
    size_t content_len = fread(content, 1, BUFFER_SIZE - 1, file);
    content[content_len] = '\0';
    fclose(file);
    
    // Parse into sentences
    char sentences[MAX_SENTENCES][MAX_SENTENCE_LENGTH];
    int num_sentences = parse_sentences(content, sentences, MAX_SENTENCES);
    
    // Check if the last sentence ends with a delimiter
    int can_append_new_sentence = 0;
    if (num_sentences > 0) {
        int last_idx = num_sentences - 1;
        int len = strlen(sentences[last_idx]);
        if (len > 0) {
            char last_char = sentences[last_idx][len - 1];
            if (last_char == '.' || last_char == '!' || last_char == '?') {
                can_append_new_sentence = 1;
            }
        }
    } else if (content_len == 0) {
        // Empty file - can write to sentence 0
        can_append_new_sentence = 1;
    }
    
    // Allow writing to:
    // 1. Any existing sentence (0 to num_sentences-1)
    // 2. The next sentence (num_sentences) ONLY if last sentence has delimiter OR file is empty
    int max_valid_index = num_sentences - 1;
    if (can_append_new_sentence) {
        max_valid_index = num_sentences;
    }
    
    if (sentence_index < 0 || sentence_index > max_valid_index) {
        response->error_code = ERR_INVALID_PARAMETERS;
        if (num_sentences == 0) {
            snprintf(response->data, BUFFER_SIZE, "File is empty. Use WRITE %s 0 to create first sentence", msg->filename);
        } else if (can_append_new_sentence) {
            snprintf(response->data, BUFFER_SIZE, "Sentence index out of range. File has %d sentence%s (valid indices: 0-%d)", 
                    num_sentences, num_sentences == 1 ? "" : "s", num_sentences);
        } else {
            snprintf(response->data, BUFFER_SIZE, "Sentence index out of range. File has %d sentence%s without delimiter (valid indices: 0-%d). Add a delimiter (.!?) to create new sentences", 
                    num_sentences, num_sentences == 1 ? "" : "s", num_sentences - 1);
        }
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    response->error_code = SUCCESS;
    pthread_mutex_unlock(&file_mutex);
}

void handle_write_commit(Message* msg, Message* response) {
    pthread_mutex_lock(&file_mutex);

    
    if (!check_access(msg->filename, msg->username, PERM_WRITE)) {
        response->error_code = ERR_UNAUTHORIZED;
        snprintf(response->data, BUFFER_SIZE, "No write access");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Load current content
    char content[BUFFER_SIZE];
    int content_len = load_file_content(msg->filename, content, BUFFER_SIZE);
    if (content_len < 0) {
        content[0] = '\0';
    }
    
    // Save undo copy
    char undo_path[MAX_PATH];
    snprintf(undo_path, MAX_PATH, "data/undo/%s.undo", msg->filename);
    FILE* undo_fp = fopen(undo_path, "w");
    if (undo_fp) {
        fputs(content, undo_fp);
        fclose(undo_fp);
    }
    
    // Parse write data: sentence_index|word_index|word|word_index|word|...
    int sentence_index;
    char* data_ptr = msg->data;
    sscanf(data_ptr, "%d|", &sentence_index);
    data_ptr = strchr(data_ptr, '|') + 1;
    
    // Parse sentences
    char sentences[MAX_SENTENCES][MAX_SENTENCE_LENGTH];
    int num_sentences = parse_sentences(content, sentences, MAX_SENTENCES);
    
    // Validate sentence index
    if (sentence_index < 0) {
        response->error_code = ERR_INVALID_INDEX;
        snprintf(response->data, BUFFER_SIZE, "Sentence index out of range");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // For empty files, only sentence 0 is valid for the first write
    if (num_sentences == 0) {
        if (sentence_index != 0) {
            response->error_code = ERR_INVALID_INDEX;
            snprintf(response->data, BUFFER_SIZE, "Can only write to sentence 0 in an empty file");
            pthread_mutex_unlock(&file_mutex);
            return;
        }
    } else {
        // Allow writing to any existing sentence or the next sentence (num_sentences)
        if (sentence_index > num_sentences) {
            response->error_code = ERR_INVALID_INDEX;
            snprintf(response->data, BUFFER_SIZE, "Sentence index out of range (max %d)", num_sentences);
            pthread_mutex_unlock(&file_mutex);
            return;
        }
    }
    
    // Get target sentence (or create empty one for new sentence)
    char sentence[MAX_SENTENCE_LENGTH];
    if (sentence_index < num_sentences) {
        strncpy(sentence, sentences[sentence_index], MAX_SENTENCE_LENGTH - 1);
        sentence[MAX_SENTENCE_LENGTH - 1] = '\0';
    } else {
        // Writing to a new sentence - start with empty sentence
        sentence[0] = '\0';
    }
    
    // Apply all edits
    // First, collect all edits
    typedef struct {
        int word_index;
        char word[MAX_WORD_LENGTH];
    } Edit;
    
    Edit edits[100];
    int edit_count = 0;
    
    while (*data_ptr != '\0' && edit_count < 100) {
        int word_index;
        char word[MAX_WORD_LENGTH];
        
        if (sscanf(data_ptr, "%d|%[^|]|", &word_index, word) != 2) {
            break;
        }
        
        edits[edit_count].word_index = word_index;
        strncpy(edits[edit_count].word, word, MAX_WORD_LENGTH - 1);
        edits[edit_count].word[MAX_WORD_LENGTH - 1] = '\0';
        edit_count++;
        
        // Move to next edit
        data_ptr = strchr(data_ptr, '|') + 1;  // Skip word_index
        data_ptr = strchr(data_ptr, '|') + 1;  // Skip word
    }
    
    // Sort edits by word_index in descending order
    // This ensures we insert from right to left, so indices remain valid
    for (int i = 0; i < edit_count - 1; i++) {
        for (int j = i + 1; j < edit_count; j++) {
            if (edits[j].word_index > edits[i].word_index) {
                Edit temp = edits[i];
                edits[i] = edits[j];
                edits[j] = temp;
            }
        }
    }
    
    // Apply edits in reverse order (high index to low)
    for (int e = 0; e < edit_count; e++) {
        char new_sentence[MAX_SENTENCE_LENGTH];
        // Get current word count for better error message
        char temp_words[MAX_WORDS][MAX_WORD_LENGTH];
        int current_word_count = parse_words(sentence, temp_words, MAX_WORDS);
        
        if (insert_word(sentence, edits[e].word_index, edits[e].word, new_sentence, MAX_SENTENCE_LENGTH) != SUCCESS) {
            response->error_code = ERR_INVALID_INDEX;
            snprintf(response->data, BUFFER_SIZE, "Invalid word index %d for sentence %d (has %d words, valid range: 0-%d)", 
                    edits[e].word_index, sentence_index, current_word_count, current_word_count);
            pthread_mutex_unlock(&file_mutex);
            return;
        }
        
        strncpy(sentence, new_sentence, MAX_SENTENCE_LENGTH - 1);
    }
    
    // Check if new sentence creates multiple sentences (due to delimiters)
    char new_sentences[MAX_SENTENCES][MAX_SENTENCE_LENGTH];
    int new_sent_count = parse_sentences(sentence, new_sentences, MAX_SENTENCES);
    
    // Replace old sentence with new sentence(s)
    char result_sentences[MAX_SENTENCES][MAX_SENTENCE_LENGTH];
    int result_count = 0;
    
    // Copy sentences before the target sentence
    for (int i = 0; i < sentence_index && i < num_sentences; i++) {
        strncpy(result_sentences[result_count++], sentences[i], MAX_SENTENCE_LENGTH - 1);
    }
    
    // Add new sentences from the edited sentence
    for (int i = 0; i < new_sent_count; i++) {
        // Trim leading/trailing whitespace from each new sentence
        char *trimmed = new_sentences[i];
        while (isspace(*trimmed)) trimmed++;
        int len = strlen(trimmed);
        while (len > 0 && isspace(trimmed[len-1])) len--;
        trimmed[len] = '\0';
        
        if (len > 0) {  // Only add non-empty sentences
            strncpy(result_sentences[result_count], trimmed, MAX_SENTENCE_LENGTH - 1);
            result_count++;
        }
    }
    
    // Copy sentences after the target sentence
    for (int i = sentence_index + 1; i < num_sentences; i++) {
        strncpy(result_sentences[result_count++], sentences[i], MAX_SENTENCE_LENGTH - 1);
    }
    
    // Rebuild full text
    // Use larger buffer for content to prevent truncation
    #define LARGE_BUFFER_SIZE (BUFFER_SIZE * 2)
    char new_content[LARGE_BUFFER_SIZE] = {0};
    rebuild_text(result_sentences, result_count, new_content, LARGE_BUFFER_SIZE - 1);
    
    // Save file
    save_file_content(msg->filename, new_content);
    
    // Update metadata
    FileInfo info;
    ACLEntry acl[MAX_ACL_ENTRIES];
    int acl_count = 0;
    
    if (load_metadata(msg->filename, &info, acl, &acl_count) == 0) {
        info.modified = time(NULL);
        get_text_stats(new_content, &info.word_count, &info.char_count, NULL);
        save_metadata(msg->filename, &info, acl, acl_count);
    }
    
    response->error_code = SUCCESS;
    snprintf(response->data, BUFFER_SIZE, "Write successful");
    
    log_message("STORAGE_SERVER", "INFO", "File written: %s by %s (sentence %d)",
               msg->filename, msg->username, sentence_index);
    
    pthread_mutex_unlock(&file_mutex);
}

void handle_delete_file(Message* msg, Message* response) {
    pthread_mutex_lock(&file_mutex);
    
    FileInfo info;
    ACLEntry acl[MAX_ACL_ENTRIES];
    int acl_count = 0;
    
    if (load_metadata(msg->filename, &info, acl, &acl_count) < 0) {
        response->error_code = ERR_FILE_NOT_FOUND;
        snprintf(response->data, BUFFER_SIZE, "File not found");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    if (strcmp(info.owner, msg->username) != 0) {
        response->error_code = ERR_UNAUTHORIZED;
        snprintf(response->data, BUFFER_SIZE, "Only owner can delete");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // First try to get an exclusive lock on the file to ensure no one is using it
    char filepath[MAX_PATH];
    snprintf(filepath, MAX_PATH, "data/files/%s", msg->filename);
    
    int fd = open(filepath, O_RDWR);
    if (fd != -1) {
        // If we can't get an exclusive lock, someone else is using the file
        if (try_lock_file(fd) == -1) {
            close(fd);
            response->error_code = ERR_FILE_IN_USE;
            snprintf(response->data, BUFFER_SIZE, "File is currently in use");
            pthread_mutex_unlock(&file_mutex);
            return;
        }
        // We have the lock, now we can safely delete
        unlock_file(fd);
        close(fd);
    }
    
    // Check if it's a directory
    struct stat st;
    int is_dir = (stat(filepath, &st) == 0 && S_ISDIR(st.st_mode));
    
    // Delete file or directory
    if (is_dir) {
        // Delete directory recursively
        char rm_cmd[MAX_PATH + 20];
        snprintf(rm_cmd, sizeof(rm_cmd), "rm -rf %s", filepath);
        if (system(rm_cmd) != 0) {
            response->error_code = ERR_INTERNAL;
            snprintf(response->data, BUFFER_SIZE, "Failed to delete folder");
            pthread_mutex_unlock(&file_mutex);
            return;
        }
    } else {
        // Delete regular file
        if (unlink(filepath) != 0 && errno != ENOENT) {
            response->error_code = ERR_INTERNAL;
            snprintf(response->data, BUFFER_SIZE, "Failed to delete file");
            pthread_mutex_unlock(&file_mutex);
            return;
        }
    }
    
    // Delete metadata
    char metapath[MAX_PATH];
    snprintf(metapath, MAX_PATH, "data/metadata/%s.meta", msg->filename);
    unlink(metapath);  // Don't care if this fails
    
    // Delete undo
    char undopath[MAX_PATH];
    snprintf(undopath, MAX_PATH, "data/undo/%s.undo", msg->filename);
    unlink(undopath);  // Don't care if this fails
    
    response->error_code = SUCCESS;
    snprintf(response->data, BUFFER_SIZE, "%s deleted", is_dir ? "Folder" : "File");
    
    log_message("STORAGE_SERVER", "INFO", "%s deleted: %s by %s", 
                is_dir ? "Folder" : "File", msg->filename, msg->username);
    
    pthread_mutex_unlock(&file_mutex);
}

void handle_undo(Message* msg, Message* response) {
    pthread_mutex_lock(&file_mutex);
    
    if (!check_access(msg->filename, msg->username, PERM_WRITE)) {
        response->error_code = ERR_UNAUTHORIZED;
        snprintf(response->data, BUFFER_SIZE, "No write access");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Load undo content
    char undo_path[MAX_PATH];
    snprintf(undo_path, MAX_PATH, "data/undo/%s.undo", msg->filename);
    
    char undo_content[BUFFER_SIZE];
    FILE* undo_fp = fopen(undo_path, "r");
    if (!undo_fp) {
        response->error_code = ERR_INVALID_PARAMETERS;
        snprintf(response->data, BUFFER_SIZE, "No undo history");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    int bytes = fread(undo_content, 1, BUFFER_SIZE - 1, undo_fp);
    undo_content[bytes] = '\0';
    fclose(undo_fp);
    
    // Save current as new undo
    char current_content[BUFFER_SIZE];
    load_file_content(msg->filename, current_content, BUFFER_SIZE);
    
    undo_fp = fopen(undo_path, "w");
    if (undo_fp) {
        fputs(current_content, undo_fp);
        fclose(undo_fp);
    }
    
    // Restore undo content
    save_file_content(msg->filename, undo_content);
    
    // Update metadata
    FileInfo info;
    ACLEntry acl[MAX_ACL_ENTRIES];
    int acl_count = 0;
    
    if (load_metadata(msg->filename, &info, acl, &acl_count) == 0) {
        info.modified = time(NULL);
        get_text_stats(undo_content, &info.word_count, &info.char_count, NULL);
        save_metadata(msg->filename, &info, acl, acl_count);
    }
    
    response->error_code = SUCCESS;
    snprintf(response->data, BUFFER_SIZE, "Undo successful");
    
    log_message("STORAGE_SERVER", "INFO", "Undo: %s by %s", msg->filename, msg->username);
    
    pthread_mutex_unlock(&file_mutex);
}

void handle_info(Message* msg, Message* response) {
    pthread_mutex_lock(&file_mutex);
    
    if (!check_access(msg->filename, msg->username, PERM_READ)) {
        response->error_code = ERR_UNAUTHORIZED;
        snprintf(response->data, BUFFER_SIZE, "No read access");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    FileInfo info;
    ACLEntry acl[MAX_ACL_ENTRIES];
    int acl_count = 0;
    
    if (load_metadata(msg->filename, &info, acl, &acl_count) < 0) {
        response->error_code = ERR_FILE_NOT_FOUND;
        snprintf(response->data, BUFFER_SIZE, "File not found");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Format metadata info
    char created_str[64], modified_str[64], accessed_str[64];
    strftime(created_str, sizeof(created_str), "%Y-%m-%d %H:%M", localtime(&info.created));
    strftime(modified_str, sizeof(modified_str), "%Y-%m-%d %H:%M", localtime(&info.modified));
    strftime(accessed_str, sizeof(accessed_str), "%Y-%m-%d %H:%M", localtime(&info.accessed));
    
    // Build access list string - show owner and all users with access
    char access_str[512] = "";
    
    // Add owner first with RW access
    snprintf(access_str, sizeof(access_str), "%s (RW)", info.owner);
    
    // Add all users from ACL
    for (int i = 0; i < acl_count; i++) {
        // Skip if this is the owner (already added)
        if (strcmp(acl[i].username, info.owner) == 0) {
            continue;
        }
        
        // Append comma and user with their permission
        char temp[128];
        const char* perm_str = (acl[i].permission & PERM_WRITE) ? "RW" : "R";
        snprintf(temp, sizeof(temp), ", %s (%s)", acl[i].username, perm_str);
        strncat(access_str, temp, sizeof(access_str) - strlen(access_str) - 1);
    }
    
    snprintf(response->data, BUFFER_SIZE,
             "--> File: %s\n--> Owner: %s\n--> Created: %s\n--> Last Modified: %s\n--> Size: %d bytes\n--> Access: %s\n--> Last Accessed: %s by %s",
             msg->filename, info.owner, created_str, modified_str, 
             info.char_count, access_str, accessed_str, info.last_accessed_by);
    
    response->error_code = SUCCESS;
    log_message("STORAGE_SERVER", "INFO", "Info: %s by %s", msg->filename, msg->username);
    
    pthread_mutex_unlock(&file_mutex);
}

void handle_stream(Message* msg, Message* response) {
    pthread_mutex_lock(&file_mutex);
    
    if (!check_access(msg->filename, msg->username, PERM_READ)) {
        response->error_code = ERR_UNAUTHORIZED;
        snprintf(response->data, BUFFER_SIZE, "No read access");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    char content[BUFFER_SIZE];
    if (load_file_content(msg->filename, content, BUFFER_SIZE) < 0) {
        response->error_code = ERR_FILE_NOT_FOUND;
        snprintf(response->data, BUFFER_SIZE, "File not found");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Parse into words
    char words[MAX_WORDS][MAX_WORD_LENGTH];
    int word_count = parse_words(content, words, MAX_WORDS);
    
    // Stream word by word with delimiter |WORD|
    response->data[0] = '\0';
    for (int i = 0; i < word_count && i < 100; i++) {  // Limit to 100 words for buffer
        strcat(response->data, "|WORD|");
        strcat(response->data, words[i]);
    }
    
    response->error_code = SUCCESS;
    log_message("STORAGE_SERVER", "INFO", "Stream: %s by %s (%d words)", 
                msg->filename, msg->username, word_count);
    
    pthread_mutex_unlock(&file_mutex);
}

void handle_add_access(Message* msg, Message* response) {
    pthread_mutex_lock(&file_mutex);
    
    // Only owner can modify ACL
    FileInfo info;
    ACLEntry acl[MAX_ACL_ENTRIES];
    int acl_count = 0;
    
    if (load_metadata(msg->filename, &info, acl, &acl_count) < 0) {
        response->error_code = ERR_FILE_NOT_FOUND;
        snprintf(response->data, BUFFER_SIZE, "File not found");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    if (strcmp(info.owner, msg->username) != 0) {
        response->error_code = ERR_UNAUTHORIZED;
        snprintf(response->data, BUFFER_SIZE, "Only owner can modify access");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Parse username and permission from data (format: username:permission)
    char target_user[MAX_USERNAME];
    char* colon = strchr(msg->data, ':');
    if (!colon) {
        response->error_code = ERR_INVALID_PARAMETERS;
        snprintf(response->data, BUFFER_SIZE, "Invalid format. Expected username:permission");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Copy the target username (everything before the colon)
    size_t user_len = colon - msg->data;
    if (user_len >= MAX_USERNAME) {
        response->error_code = ERR_INVALID_PARAMETERS;
        snprintf(response->data, BUFFER_SIZE, "Username too long");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    strncpy(target_user, msg->data, user_len);
    target_user[user_len] = '\0';
    
    // Get the permission character (should be R or W)
    char perm_char = colon[1];
    if (perm_char != 'R' && perm_char != 'W') {
        response->error_code = ERR_INVALID_PARAMETERS;
        snprintf(response->data, BUFFER_SIZE, "Invalid permission. Use R for read or W for write");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Set the permission - W gives both read and write, R gives read only
    int permission = (perm_char == 'R') ? PERM_READ : (PERM_READ | PERM_WRITE);
    
    // Check if user already in ACL
    for (int i = 0; i < acl_count; i++) {
        if (strcmp(acl[i].username, target_user) == 0) {
            response->error_code = ERR_INVALID_PARAMETERS;
            snprintf(response->data, BUFFER_SIZE, "User already has access");
            pthread_mutex_unlock(&file_mutex);
            return;
        }
    }
    
    // Add to ACL
    if (acl_count >= MAX_ACL_ENTRIES) {
        response->error_code = ERR_INVALID_PARAMETERS;
        snprintf(response->data, BUFFER_SIZE, "ACL full");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    strncpy(acl[acl_count].username, target_user, MAX_USERNAME - 1);
    acl[acl_count].permission = permission;
    acl_count++;
    
    save_metadata(msg->filename, &info, acl, acl_count);
    
    response->error_code = SUCCESS;
    snprintf(response->data, BUFFER_SIZE, "Access granted to %s", target_user);
    log_message("STORAGE_SERVER", "INFO", "AddAccess: %s granted to %s by %s", 
                msg->filename, target_user, msg->username);
    
    pthread_mutex_unlock(&file_mutex);
}

void handle_rem_access(Message* msg, Message* response) {
    pthread_mutex_lock(&file_mutex);
    
    // Only owner can modify ACL
    FileInfo info;
    ACLEntry acl[MAX_ACL_ENTRIES];
    int acl_count = 0;
    
    if (load_metadata(msg->filename, &info, acl, &acl_count) < 0) {
        response->error_code = ERR_FILE_NOT_FOUND;
        snprintf(response->data, BUFFER_SIZE, "File not found");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    if (strcmp(info.owner, msg->username) != 0) {
        response->error_code = ERR_UNAUTHORIZED;
        snprintf(response->data, BUFFER_SIZE, "Only owner can modify access");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Parse username from data
    char target_user[MAX_USERNAME];
    sscanf(msg->data, "%s", target_user);
    
    // Find and remove from ACL
    int found = 0;
    for (int i = 0; i < acl_count; i++) {
        if (strcmp(acl[i].username, target_user) == 0) {
            // Shift remaining entries
            for (int j = i; j < acl_count - 1; j++) {
                acl[j] = acl[j + 1];
            }
            acl_count--;
            found = 1;
            break;
        }
    }
    
    if (!found) {
        response->error_code = ERR_INVALID_PARAMETERS;
        snprintf(response->data, BUFFER_SIZE, "User not in ACL");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    save_metadata(msg->filename, &info, acl, acl_count);
    
    response->error_code = SUCCESS;
    snprintf(response->data, BUFFER_SIZE, "Access revoked from %s", target_user);
    log_message("STORAGE_SERVER", "INFO", "RemAccess: %s revoked from %s by %s", 
                msg->filename, target_user, msg->username);
    
    pthread_mutex_unlock(&file_mutex);
}

// FILEINFO: Get detailed file information
void handle_fileinfo(Message* msg, Message* response) {
    pthread_mutex_lock(&file_mutex);
    
    if (!check_access(msg->filename, msg->username, PERM_READ)) {
        response->error_code = ERR_UNAUTHORIZED;
        snprintf(response->data, BUFFER_SIZE, "No read access");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    FileInfo info;
    ACLEntry acl[MAX_ACL_ENTRIES];
    int acl_count = 0;
    
    if (load_metadata(msg->filename, &info, acl, &acl_count) < 0) {
        response->error_code = ERR_FILE_NOT_FOUND;
        snprintf(response->data, BUFFER_SIZE, "File not found");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Get file size
    char filepath[MAX_PATH];
    snprintf(filepath, MAX_PATH, "data/files/%s", msg->filename);
    struct stat st;
    long file_size = 0;
    if (stat(filepath, &st) == 0) {
        file_size = st.st_size;
    }
    
    // Format timestamps
    char created_str[64], modified_str[64], accessed_str[64];
    strftime(created_str, sizeof(created_str), "%Y-%m-%d %H:%M:%S", localtime(&info.created));
    strftime(modified_str, sizeof(modified_str), "%Y-%m-%d %H:%M:%S", localtime(&info.modified));
    strftime(accessed_str, sizeof(accessed_str), "%Y-%m-%d %H:%M:%S", localtime(&info.accessed));
    
    // Count sentences from content
    char content[BUFFER_SIZE];
    int sentence_count = 0;
    if (load_file_content(msg->filename, content, BUFFER_SIZE) >= 0) {
        get_text_stats(content, NULL, NULL, &sentence_count);
    }
    
    // Rebuild content from sentences
    char new_content[BUFFER_SIZE] = "";
    char result_sentences[MAX_SENTENCES][MAX_SENTENCE_LENGTH];
    int result_count = parse_sentences(content, result_sentences, MAX_SENTENCES);
    for (int i = 0; i < result_count; i++) {
        if (i > 0) {
            // Only add space if the previous sentence doesn't end with a delimiter
            int prev_len = strlen(result_sentences[i-1]);
            if (prev_len > 0) {
                char last_char = result_sentences[i-1][prev_len-1];
                if (last_char != '.' && last_char != '!' && last_char != '?') {
                    strncat(new_content, " ", BUFFER_SIZE - strlen(new_content) - 1);
                }
            }
        }
        strncat(new_content, result_sentences[i], BUFFER_SIZE - strlen(new_content) - 1);
    }
    
    // Build response with complete file information
    snprintf(response->data, BUFFER_SIZE,
             "=== File Information ===\n"
             "Filename: %s\n"
             "Owner: %s\n"
             "Size: %ld bytes\n"
             "Created: %s\n"
             "Modified: %s\n"
             "Last Accessed: %s by %s\n"
             "Words: %d\n"
             "Characters: %d\n"
             "Sentences: %d\n"
             "Storage Server: %s\n"
             "Access Control List: ",
             msg->filename, info.owner, file_size, 
             created_str, modified_str, accessed_str, info.last_accessed_by,
             info.word_count, info.char_count, sentence_count, info.ss_id);
    
    if (acl_count == 0) {
        strcat(response->data, "none\n");
    } else {
        char acl_str[256] = "";
        for (int i = 0; i < acl_count; i++) {
            strcat(acl_str, acl[i].username);
            strcat(acl_str, " (");
            strcat(acl_str, acl[i].permission == PERM_READ ? "read" : "write");
            strcat(acl_str, ")");
            if (i < acl_count - 1) strcat(acl_str, ", ");
        }
        strcat(response->data, acl_str);
        strcat(response->data, "\n");
    }
    
    response->error_code = SUCCESS;
    log_message("STORAGE_SERVER", "INFO", "FileInfo: %s by %s", msg->filename, msg->username);
    
    pthread_mutex_unlock(&file_mutex);
}

// COPY: Copy file to new name
void handle_copy(Message* msg, Message* response) {
    pthread_mutex_lock(&file_mutex);
    
    // Parse: source|destination
    char source[MAX_FILENAME], destination[MAX_FILENAME];
    if (sscanf(msg->data, "%[^|]|%s", source, destination) != 2) {
        response->error_code = ERR_INVALID_PARAMETERS;
        strcpy(response->data, "Invalid parameters. Use: COPY source destination");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Check read access on source
    if (!check_access(source, msg->username, PERM_READ)) {
        response->error_code = ERR_UNAUTHORIZED;
        snprintf(response->data, BUFFER_SIZE, "No read access to source file");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Load source metadata and content
    FileInfo src_info;
    ACLEntry src_acl[MAX_ACL_ENTRIES];
    int src_acl_count = 0;
    
    if (load_metadata(source, &src_info, src_acl, &src_acl_count) < 0) {
        response->error_code = ERR_FILE_NOT_FOUND;
        snprintf(response->data, BUFFER_SIZE, "Source file not found");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Check if destination exists
    FileInfo dest_info;
    ACLEntry dest_acl[MAX_ACL_ENTRIES];
    int dest_acl_count = 0;
    if (load_metadata(destination, &dest_info, dest_acl, &dest_acl_count) == 0) {
        response->error_code = ERR_FILE_EXISTS;
        snprintf(response->data, BUFFER_SIZE, "Destination file already exists");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Load source content
    char content[BUFFER_SIZE];
    if (load_file_content(source, content, BUFFER_SIZE) < 0) {
        response->error_code = ERR_INTERNAL;
        snprintf(response->data, BUFFER_SIZE, "Failed to read source file");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Create destination file with current user as owner
    FileInfo new_info;
    strncpy(new_info.filename, destination, MAX_FILENAME);
    strncpy(new_info.owner, msg->username, MAX_USERNAME);
    strncpy(new_info.ss_id, src_info.ss_id, sizeof(new_info.ss_id));
    new_info.created = time(NULL);
    new_info.modified = new_info.created;
    new_info.accessed = new_info.created;
    strncpy(new_info.last_accessed_by, msg->username, MAX_USERNAME);
    new_info.word_count = src_info.word_count;
    new_info.char_count = src_info.char_count;
    
    // Save destination content
    if (save_file_content(destination, content) < 0) {
        response->error_code = ERR_INTERNAL;
        snprintf(response->data, BUFFER_SIZE, "Failed to write destination file");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Save destination metadata (empty ACL - only owner access)
    ACLEntry empty_acl[MAX_ACL_ENTRIES];
    save_metadata(destination, &new_info, empty_acl, 0);
    
    response->error_code = SUCCESS;
    snprintf(response->data, BUFFER_SIZE, "File copied: %s -> %s", source, destination);
    log_message("STORAGE_SERVER", "INFO", "Copy: %s -> %s by %s", 
                source, destination, msg->username);
    
    pthread_mutex_unlock(&file_mutex);
}

// Create folder with support for nested directories
void handle_create_folder(Message* msg, Message* response) {
    pthread_mutex_lock(&file_mutex);
    
    char folderpath[MAX_PATH];
    snprintf(folderpath, sizeof(folderpath), "data/files/%s", msg->filename);
    
    // Validate folder name (prevent directory traversal)
    if (strstr(msg->filename, "..") != NULL || strstr(msg->filename, "//") != NULL) {
        response->error_code = ERR_INVALID_PARAMETERS;
        strcpy(response->data, "Invalid folder name");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Create all directories in the path
    char* path = strdup(folderpath);
    char* p = path;
    
    // Skip leading slashes
    while (*p == '/') p++;
    
    // Process each directory in the path
    while (*p) {
        // Find next slash
        char* next_slash = strchr(p, '/');
        if (next_slash) *next_slash = '\0';
        
        // Check if current path component exists
        struct stat st;
        if (stat(path, &st) != 0) {
            // Create directory if it doesn't exist
            if (mkdir(path, 0755) != 0 && errno != EEXIST) {
                free(path);
                response->error_code = ERR_INTERNAL;
                snprintf(response->data, BUFFER_SIZE, "Failed to create directory: %s", strerror(errno));
                pthread_mutex_unlock(&file_mutex);
                return;
            }
        } else if (!S_ISDIR(st.st_mode)) {
            // Path exists but is not a directory
            free(path);
            response->error_code = ERR_INVALID_PARAMETERS;
            snprintf(response->data, BUFFER_SIZE, "Path component '%s' exists but is not a directory", p);
            pthread_mutex_unlock(&file_mutex);
            return;
        }
        
        if (!next_slash) break;
        
        // Restore slash and move to next component
        *next_slash = '/';
        p = next_slash + 1;
    }
    
    free(path);
    
    // Create folder metadata
    FileInfo info;
    memset(&info, 0, sizeof(FileInfo));
    strncpy(info.filename, msg->filename, MAX_FILENAME - 1);
    strncpy(info.owner, msg->username, MAX_USERNAME - 1);
    info.created = time(NULL);
    info.modified = info.created;
    info.accessed = info.created;
    strncpy(info.last_accessed_by, msg->username, MAX_USERNAME - 1);
    info.word_count = 0;
    info.char_count = 0;
    info.is_directory = 1;
    strncpy(info.path, msg->filename, MAX_PATH - 1);
    
    // Save metadata
    ACLEntry acl[MAX_ACL_ENTRIES];
    int acl_count = 0;
    
    if (save_metadata(msg->filename, &info, acl, acl_count) != 0) {
        response->error_code = ERR_INTERNAL;
        strcpy(response->data, "Failed to save folder metadata");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    response->error_code = SUCCESS;
    snprintf(response->data, BUFFER_SIZE, "Folder '%s' created successfully", msg->filename);
    log_message("STORAGE_SERVER", "INFO", "Folder created: %s by %s", 
                msg->filename, msg->username);
                
    pthread_mutex_unlock(&file_mutex);
}

// Move file or directory to a new location
void handle_move_file(Message* msg, Message* response) {
    pthread_mutex_lock(&file_mutex);
    
    char source_path[MAX_PATH], dest_path[MAX_PATH];
    
    // Parse: source_path|destination_path
    char* source = strtok(msg->data, "|");
    char* dest = strtok(NULL, "|");
    
    if (!source || !dest) {
        response->error_code = ERR_INVALID_PARAMETERS;
        strcpy(response->data, "Invalid parameters. Usage: MOVE <source> <destination>");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Validate paths (prevent directory traversal)
    if (strstr(source, "..") != NULL || strstr(dest, "..") != NULL ||
        strstr(source, "//") != NULL || strstr(dest, "//") != NULL) {
        response->error_code = ERR_INVALID_PARAMETERS;
        strcpy(response->data, "Invalid path");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Build full paths
    snprintf(source_path, sizeof(source_path), "data/files/%s", source);
    snprintf(dest_path, sizeof(dest_path), "data/files/%s", dest);
    
    // Check if source exists
    struct stat st;
    if (stat(source_path, &st) != 0) {
        response->error_code = ERR_FILE_NOT_FOUND;
        snprintf(response->data, BUFFER_SIZE, "Source '%s' not found", source);
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // If destination is a directory, append the source filename
    if (stat(dest_path, &st) == 0 && S_ISDIR(st.st_mode)) {
        const char* filename = strrchr(source, '/');
        if (filename) {
            filename++; // Skip the '/'
        } else {
            filename = source;
        }
        snprintf(dest_path, sizeof(dest_path), "data/files/%s/%s", dest, filename);
    }
    
    // Create destination directory if it doesn't exist
    char dest_dir[MAX_PATH];
    strncpy(dest_dir, dest_path, strrchr(dest_path, '/') - dest_path);
    dest_dir[strrchr(dest_path, '/') - dest_path] = '\0';
    
    struct stat st_dir;
    if (stat(dest_dir, &st_dir) != 0) {
        // Create all directories in the path
        char* path = strdup(dest_dir);
        char* p = path;
        
        // Skip leading slashes
        while (*p == '/') p++;
        
        // Process each directory in the path
        while (*p) {
            // Find next slash
            char* next_slash = strchr(p, '/');
            if (next_slash) *next_slash = '\0';
            
            // Create directory if it doesn't exist
            if (mkdir(path, 0755) != 0 && errno != EEXIST) {
                free(path);
                response->error_code = ERR_INTERNAL;
                snprintf(response->data, BUFFER_SIZE, "Failed to create directory: %s", strerror(errno));
                pthread_mutex_unlock(&file_mutex);
                return;
            }
            
            if (!next_slash) break;
            
            // Restore slash and move to next component
            *next_slash = '/';
            p = next_slash + 1;
        }
        
        free(path);
    }
    
    // Move the file or directory
    if (rename(source_path, dest_path) != 0) {
        response->error_code = ERR_INTERNAL;
        snprintf(response->data, BUFFER_SIZE, "Failed to move: %s", strerror(errno));
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Update metadata path if it's a file
    if (!S_ISDIR(st.st_mode)) {
        char source_meta[MAX_PATH], dest_meta[MAX_PATH];
        snprintf(source_meta, sizeof(source_meta), "data/metadata/%s.meta", source);
        
        // Construct destination metadata path
        const char* dest_filename = strrchr(dest_path, '/');
        if (dest_filename) dest_filename++;
        else dest_filename = dest_path;
        
        // If destination is a directory, use the source filename
        if (strcmp(dest, dest_dir) != 0) {
            const char* src_filename = strrchr(source, '/');
            if (src_filename) src_filename++;
            else src_filename = source;
            
            snprintf(dest_meta, sizeof(dest_meta), "data/metadata/%s/%s.meta", dest, src_filename);
        } else {
            snprintf(dest_meta, sizeof(dest_meta), "data/metadata/%s/%s.meta", dest, 
                    strrchr(source, '/') ? strrchr(source, '/') + 1 : source);
        }
        
        // Create destination metadata directory if it doesn't exist
        char meta_dir[MAX_PATH];
        strncpy(meta_dir, dest_meta, strrchr(dest_meta, '/') - dest_meta);
        meta_dir[strrchr(dest_meta, '/') - dest_meta] = '\0';
        
        if (stat(meta_dir, &st_dir) != 0) {
            // Create all directories in the path
            char* path = strdup(meta_dir);
            char* p = path;
            
            // Skip leading slashes
            while (*p == '/') p++;
            
            // Process each directory in the path
            while (*p) {
                // Find next slash
                char* next_slash = strchr(p, '/');
                if (next_slash) *next_slash = '\0';
                
                // Create directory if it doesn't exist
                if (mkdir(path, 0755) != 0 && errno != EEXIST) {
                    free(path);
                    response->error_code = ERR_INTERNAL;
                    snprintf(response->data, BUFFER_SIZE, "Failed to create metadata directory: %s", strerror(errno));
                    pthread_mutex_unlock(&file_mutex);
                    return;
                }
                
                if (!next_slash) break;
                
                // Restore slash and move to next component
                *next_slash = '/';
                p = next_slash + 1;
            }
            
            free(path);
        }
        
        // Move the metadata file
        if (rename(source_meta, dest_meta) != 0 && errno != ENOENT) {
            // If the source metadata doesn't exist, that's fine - we'll create a new one
            if (errno != ENOENT) {
                response->error_code = ERR_INTERNAL;
                snprintf(response->data, BUFFER_SIZE, "Failed to move metadata: %s", strerror(errno));
                pthread_mutex_unlock(&file_mutex);
                return;
            }
        }
    }
    
    response->error_code = SUCCESS;
    snprintf(response->data, BUFFER_SIZE, "Moved '%s' to '%s'", 
             strrchr(source, '/') ? strrchr(source, '/') + 1 : source, 
             dest);
    
    log_message("STORAGE_SERVER", "INFO", "File moved: %s -> %s by %s", 
               source, dest, msg->username);
               
    pthread_mutex_unlock(&file_mutex);
}

// View folder contents with detailed information
void handle_view_folder(Message* msg, Message* response) {
    pthread_mutex_lock(&file_mutex);
    
    char folderpath[MAX_PATH];
    snprintf(folderpath, sizeof(folderpath), "data/files/%s", msg->filename);
    
    // Validate path (prevent directory traversal)
    if (strstr(msg->filename, "..") != NULL || strstr(msg->filename, "//") != NULL) {
        response->error_code = ERR_INVALID_PARAMETERS;
        strcpy(response->data, "Invalid folder path");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    DIR* dir = opendir(folderpath);
    if (!dir) {
        response->error_code = ERR_FILE_NOT_FOUND;
        snprintf(response->data, BUFFER_SIZE, "Folder '%s' not found: %s", msg->filename, strerror(errno));
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Initialize response buffer
    char* result = (char*)malloc(BUFFER_SIZE);
    if (!result) {
        closedir(dir);
        response->error_code = ERR_INTERNAL;
        strcpy(response->data, "Memory allocation failed");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Add header
    int pos = snprintf(result, BUFFER_SIZE, "\nContents of '%s':\n", 
                      strcmp(msg->filename, "") == 0 ? "/" : msg->filename);
    
    // Add column headers
    pos += snprintf(result + pos, BUFFER_SIZE - pos, 
                   "%-40s %10s  %-15s  %-16s  %s\n", 
                   "Name", "Size", "Owner", "Modified", "Last Accessed By");
    pos += snprintf(result + pos, BUFFER_SIZE - pos, 
                   "%-40s %10s  %-15s  %-16s  %s\n", 
                   "----", "----", "-----", "--------", "----------------");
    
    struct dirent* entry;
    int count = 0;
    
    // First count the number of entries
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        count++;
    }
    rewinddir(dir);
    
    // Allocate array to store entries for sorting
    struct dirent** entries = (struct dirent**)malloc(count * sizeof(struct dirent*));
    if (!entries) {
        free(result);
        closedir(dir);
        response->error_code = ERR_INTERNAL;
        strcpy(response->data, "Memory allocation failed");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Read directory entries
    int i = 0;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        
        // Allocate memory for the dirent structure
        entries[i] = (struct dirent*)malloc(sizeof(struct dirent) + strlen(entry->d_name) + 1);
        if (!entries[i]) {
            // Free previously allocated entries
            for (int j = 0; j < i; j++) {
                free(entries[j]);
            }
            free(entries);
            free(result);
            closedir(dir);
            response->error_code = ERR_INTERNAL;
            strcpy(response->data, "Memory allocation failed");
            pthread_mutex_unlock(&file_mutex);
            return;
        }
        
        // Copy the dirent structure
        memcpy(entries[i], entry, sizeof(struct dirent) + strlen(entry->d_name) + 1);
        i++;
    }
    
    closedir(dir);
    
    // Sort entries alphabetically
    for (int j = 0; j < count - 1; j++) {
        for (int k = j + 1; k < count; k++) {
            if (strcasecmp(entries[j]->d_name, entries[k]->d_name) > 0) {
                struct dirent* temp = entries[j];
                entries[j] = entries[k];
                entries[k] = temp;
            }
        }
    }
    
    // Process each entry
    for (i = 0; i < count; i++) {
        entry = entries[i];
        char fullpath[MAX_PATH];
        snprintf(fullpath, sizeof(fullpath), "%s/%s", folderpath, entry->d_name);
        
        struct stat st;
        if (stat(fullpath, &st) != 0) {
            continue;
        }
        
        // Get relative path for metadata lookup
        char rel_path[MAX_PATH];
        if (strcmp(msg->filename, "") == 0) {
            snprintf(rel_path, sizeof(rel_path), "%s", entry->d_name);
        } else {
            snprintf(rel_path, sizeof(rel_path), "%s/%s", msg->filename, entry->d_name);
        }
        
        // Get file metadata if available
        FileInfo info;
        ACLEntry acl[MAX_ACL_ENTRIES];
        int acl_count = 0;
        
        if (load_metadata(rel_path, &info, acl, &acl_count) == 0) {
            // Format last modified time
            char time_str[64];
            struct tm* timeinfo = localtime(&info.modified);
            strftime(time_str, sizeof(time_str), "%Y-%m-%d %H:%M", timeinfo);
            
            if (S_ISDIR(st.st_mode)) {
                // Count items in directory
                int item_count = 0;
                DIR* subdir = opendir(fullpath);
                if (subdir) {
                    struct dirent* subentry;
                    while ((subentry = readdir(subdir)) != NULL) {
                        if (strcmp(subentry->d_name, ".") != 0 && strcmp(subentry->d_name, "..") != 0) {
                            item_count++;
                        }
                    }
                    closedir(subdir);
                }
                
                // Add directory entry
                pos += snprintf(result + pos, BUFFER_SIZE - pos, 
                              "%s%-40s %10s  %-15s  %s  %s\n",
                              S_ISLNK(st.st_mode) ? "@" : "/",
                              entry->d_name, 
                              "", // No size for directories
                              info.owner,
                              time_str,
                              info.last_accessed_by);
            } else {
                // Add file entry
                char size_str[16];
                if (st.st_size < 1024) {
                    snprintf(size_str, sizeof(size_str), "%ld B", (long)st.st_size);
                } else if (st.st_size < 1024 * 1024) {
                    snprintf(size_str, sizeof(size_str), "%.1f KB", (double)st.st_size / 1024);
                } else {
                    snprintf(size_str, sizeof(size_str), "%.1f MB", (double)st.st_size / (1024 * 1024));
                }
                
                pos += snprintf(result + pos, BUFFER_SIZE - pos, 
                              "%s%-40s %10s  %-15s  %s  %s\n",
                              S_ISLNK(st.st_mode) ? "@" : " ",
                              entry->d_name, 
                              size_str,
                              info.owner,
                              time_str,
                              info.last_accessed_by);
            }
        } else {
            // Fallback to basic info if metadata not available
            if (S_ISDIR(st.st_mode)) {
                pos += snprintf(result + pos, BUFFER_SIZE - pos, 
                              "%s%-40s %10s  %-15s  %-16s  %s\n",
                              "/",
                              entry->d_name, 
                              "", "", "", "");
            } else {
                char size_str[16];
                if (st.st_size < 1024) {
                    snprintf(size_str, sizeof(size_str), "%ld B", (long)st.st_size);
                } else if (st.st_size < 1024 * 1024) {
                    snprintf(size_str, sizeof(size_str), "%.1f KB", (double)st.st_size / 1024);
                } else {
                    snprintf(size_str, sizeof(size_str), "%.1f MB", (double)st.st_size / (1024 * 1024));
                }
                
                pos += snprintf(result + pos, BUFFER_SIZE - pos, 
                              " %-40s %10s  %-15s  %-16s  %s\n",
                              entry->d_name, 
                              size_str,
                              "-", "-", "-");
            }
        }
        
        // Check if we're running out of buffer space
        if (pos > BUFFER_SIZE - 512) {
            // Add a message that the output was truncated
            pos = snprintf(result + BUFFER_SIZE - 64, 64, "\n... (output truncated)");
            break;
        }
    }
    
    // Free allocated memory
    for (i = 0; i < count; i++) {
        free(entries[i]);
    }
    free(entries);
    
    if (count == 0) {
        pos += snprintf(result + pos, BUFFER_SIZE - pos, "Folder is empty\n");
    } else {
        // Add summary
        pos += snprintf(result + pos, BUFFER_SIZE - pos, "\nTotal: %d item%s\n", 
                       count, count == 1 ? "" : "s");
    }
    
    // Ensure null termination
    if (pos >= BUFFER_SIZE) {
        pos = BUFFER_SIZE - 1;
    }
    result[pos] = '\0';
    
    response->error_code = SUCCESS;
    strncpy(response->data, result, BUFFER_SIZE - 1);
    response->data[BUFFER_SIZE - 1] = '\0';
    
    free(result);
    log_message("STORAGE_SERVER", "INFO", "ViewFolder: %s by %s (%d items)", 
                msg->filename, msg->username, count);
    
    pthread_mutex_unlock(&file_mutex);
}

// BONUS: Save checkpoint
void handle_checkpoint(Message* msg, Message* response) {
    pthread_mutex_lock(&file_mutex);
    
    // Parse: filename|tag
    char filename[MAX_PATH], tag[64];
    if (sscanf(msg->data, "%[^|]|%s", filename, tag) != 2) {
        response->error_code = ERR_INVALID_PARAMETERS;
        strcpy(response->data, "Usage: CHECKPOINT <filename> <tag>");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Validate tag (alphanumeric and underscores only)
    for (char* p = tag; *p; p++) {
        if (!isalnum(*p) && *p != '_') {
            response->error_code = ERR_INVALID_PARAMETERS;
            strcpy(response->data, "Tag can only contain alphanumeric characters and underscores");
            pthread_mutex_unlock(&file_mutex);
            return;
        }
    }
    
    // Build full file path
    char filepath[MAX_PATH];
    snprintf(filepath, sizeof(filepath), "data/files/%s", filename);
    
    // Check if file exists and is accessible
    if (access(filepath, F_OK) != 0) {
        response->error_code = ERR_FILE_NOT_FOUND;
        snprintf(response->data, BUFFER_SIZE, "File not found: %s", filename);
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Ensure checkpoints directory exists
    char checkpoints_dir[MAX_PATH];
    snprintf(checkpoints_dir, sizeof(checkpoints_dir), "data/checkpoints");
    if (access(checkpoints_dir, F_OK) != 0) {
        if (mkdir(checkpoints_dir, 0755) != 0) {
            response->error_code = ERR_INTERNAL;
            snprintf(response->data, BUFFER_SIZE, "Failed to create checkpoints directory");
            pthread_mutex_unlock(&file_mutex);
            return;
        }
    }
    
    // Create a safe filename for the checkpoint
    char safe_filename[MAX_PATH];
    char* p = safe_filename;
    for (const char* c = filename; *c && p < safe_filename + MAX_PATH - 1; c++) {
        *p++ = (*c == '/') ? '_' : *c;
    }
    *p = '\0';
    
    // Build checkpoint path
    char checkpoint_path[MAX_PATH];
    snprintf(checkpoint_path, sizeof(checkpoint_path), "%s/%s_%s.ckpt", 
             checkpoints_dir, safe_filename, tag);
    
    // Read file content
    char* content = load_file(filepath);
    if (!content) {
        response->error_code = ERR_INTERNAL;
        snprintf(response->data, BUFFER_SIZE, "Failed to read file: %s", strerror(errno));
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Save checkpoint
    FILE* fp = fopen(checkpoint_path, "w");
    if (!fp) {
        free(content);
        response->error_code = ERR_INTERNAL;
        snprintf(response->data, BUFFER_SIZE, "Failed to create checkpoint: %s", strerror(errno));
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Write checkpoint metadata and content
    time_t now = time(NULL);
    fprintf(fp, "%ld\n%s\n%s\n%s\n", now, msg->username, filename, content);
    fclose(fp);
    free(content);
    
    response->error_code = SUCCESS;
    snprintf(response->data, BUFFER_SIZE, "Checkpoint '%s' created for %s at %s", 
             tag, filename, ctime(&now));
    response->data[strlen(response->data)-1] = '\0'; // Remove newline from ctime
             
    log_message("STORAGE_SERVER", "INFO", "Checkpoint created: %s@%s by %s", 
               filename, tag, msg->username);
    
    pthread_mutex_unlock(&file_mutex);
}

// BONUS: View checkpoint
void handle_view_checkpoint(Message* msg, Message* response) {
    pthread_mutex_lock(&file_mutex);
    
    // Parse: filename|tag
    char filename[MAX_FILENAME], tag[64];
    if (sscanf(msg->data, "%[^|]|%s", filename, tag) != 2) {
        response->error_code = ERR_INVALID_PARAMETERS;
        strcpy(response->data, "Invalid parameters");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    char checkpoint_path[MAX_PATH];
    snprintf(checkpoint_path, MAX_PATH, "data/checkpoints/%s_%s.ckpt", filename, tag);
    
    FILE* fp = fopen(checkpoint_path, "r");
    if (!fp) {
        response->error_code = ERR_FILE_NOT_FOUND;
        strcpy(response->data, "Checkpoint not found");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    char timestamp_str[64];
    fgets(timestamp_str, sizeof(timestamp_str), fp);
    
    char content[BUFFER_SIZE];
    size_t bytes = fread(content, 1, BUFFER_SIZE - 1, fp);
    content[bytes] = '\0';
    fclose(fp);
    
    response->error_code = SUCCESS;
    snprintf(response->data, BUFFER_SIZE, "%s", content);
    log_message("STORAGE_SERVER", "INFO", "ViewCheckpoint: %s tag=%s by %s", 
                filename, tag, msg->username);
    
    pthread_mutex_unlock(&file_mutex);
}

// BONUS: Revert to checkpoint
void handle_revert_checkpoint(Message* msg, Message* response) {
    pthread_mutex_lock(&file_mutex);
    
    // Parse: filename|tag
    char filename[MAX_FILENAME], tag[64];
    if (sscanf(msg->data, "%[^|]|%s", filename, tag) != 2) {
        response->error_code = ERR_INVALID_PARAMETERS;
        strcpy(response->data, "Invalid parameters");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    char checkpoint_path[MAX_PATH];
    snprintf(checkpoint_path, MAX_PATH, "data/checkpoints/%s_%s.ckpt", filename, tag);
    
    FILE* fp = fopen(checkpoint_path, "r");
    if (!fp) {
        response->error_code = ERR_FILE_NOT_FOUND;
        strcpy(response->data, "Checkpoint not found");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    char timestamp_str[64];
    fgets(timestamp_str, sizeof(timestamp_str), fp);
    
    char content[BUFFER_SIZE];
    size_t bytes = fread(content, 1, BUFFER_SIZE - 1, fp);
    content[bytes] = '\0';
    fclose(fp);
    
    // Save current content to undo
    char* current = load_file(filename);
    if (current) {
        char undo_path[MAX_PATH];
        snprintf(undo_path, MAX_PATH, "data/undo/%s.undo", filename);
        FILE* undo_fp = fopen(undo_path, "w");
        if (undo_fp) {
            fprintf(undo_fp, "%s", current);
            fclose(undo_fp);
        }
        free(current);
    }
    
    // Restore checkpoint content
    save_file(filename, content);
    
    response->error_code = SUCCESS;
    snprintf(response->data, BUFFER_SIZE, "Reverted to checkpoint: %s", tag);
    log_message("STORAGE_SERVER", "INFO", "Revert: %s to tag=%s by %s", 
                filename, tag, msg->username);
    
    pthread_mutex_unlock(&file_mutex);
}

// BONUS: List checkpoints
void handle_list_checkpoints(Message* msg, Message* response) {
    pthread_mutex_lock(&file_mutex);
    
    DIR* dir = opendir("data/checkpoints");
    if (!dir) {
        response->error_code = ERR_INTERNAL;
        strcpy(response->data, "No checkpoints directory");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    char result[BUFFER_SIZE] = "";
    struct dirent* entry;
    int count = 0;
    char prefix[MAX_FILENAME + 1];
    snprintf(prefix, sizeof(prefix), "%s_", msg->filename);
    
    while ((entry = readdir(dir)) != NULL) {
        if (strncmp(entry->d_name, prefix, strlen(prefix)) == 0) {
            // Extract tag from filename
            char* tag_start = entry->d_name + strlen(prefix);
            char* tag_end = strstr(tag_start, ".ckpt");
            if (tag_end) {
                if (count > 0) strcat(result, "\n");
                strncat(result, tag_start, tag_end - tag_start);
                count++;
            }
        }
    }
    closedir(dir);
    
    response->error_code = SUCCESS;
    if (count == 0) {
        strcpy(response->data, "No checkpoints found");
    } else {
        snprintf(response->data, BUFFER_SIZE, "%s", result);
    }
    log_message("STORAGE_SERVER", "INFO", "ListCheckpoints: %s by %s (%d found)", 
                msg->filename, msg->username, count);
    
    pthread_mutex_unlock(&file_mutex);
}

// BONUS: Request access to a file
void handle_request_access(Message* msg, Message* response) {
    pthread_mutex_lock(&file_mutex);
    
    char filename[MAX_FILENAME], permission_str[16];
    int permission;
    
    // Parse filename and permission type
    if (sscanf(msg->data, "%[^|]|%s", filename, permission_str) != 2) {
        response->error_code = ERR_INVALID_PARAMETERS;
        strcpy(response->data, "Usage: REQUESTACCESS <filename> <read|write>");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Parse permission type
    if (strcasecmp(permission_str, "read") == 0) {
        permission = PERM_READ;
    } else if (strcasecmp(permission_str, "write") == 0) {
        permission = PERM_WRITE;
    } else {
        response->error_code = ERR_INVALID_PARAMETERS;
        strcpy(response->data, "Invalid permission. Must be 'read' or 'write'");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Check if file exists
    char filepath[MAX_PATH];
    snprintf(filepath, sizeof(filepath), "data/files/%s", filename);
    
    if (access(filepath, F_OK) != 0) {
        response->error_code = ERR_FILE_NOT_FOUND;
        snprintf(response->data, BUFFER_SIZE, "File not found: %s", filename);
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Check if user already has the requested permission
    FileInfo info;
    ACLEntry acl[MAX_ACL_ENTRIES];
    int acl_count = 0;
    
    if (load_metadata(filename, &info, acl, &acl_count) == 0) {
        // Check if user is the owner
        if (strcmp(info.owner, msg->username) == 0) {
            response->error_code = ERR_PERMISSION_DENIED;
            strcpy(response->data, "You are the owner of this file");
            pthread_mutex_unlock(&file_mutex);
            return;
        }
        
        // Check if user already has the requested permission
        for (int i = 0; i < acl_count; i++) {
            if (strcmp(acl[i].username, msg->username) == 0) {
                if ((acl[i].permission & permission) == permission) {
                    response->error_code = ERR_PERMISSION_DENIED;
                    snprintf(response->data, BUFFER_SIZE, 
                            "You already have %s permission for this file", 
                            permission == PERM_READ ? "read" : "write");
                    pthread_mutex_unlock(&file_mutex);
                    return;
                }
            }
        }
    } else {
        response->error_code = ERR_INTERNAL;
        strcpy(response->data, "Failed to load file metadata");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Create requests directory if it doesn't exist
    if (mkdir("data/requests", 0755) != 0 && errno != EEXIST) {
        response->error_code = ERR_INTERNAL;
        snprintf(response->data, BUFFER_SIZE, "Failed to create requests directory: %s", strerror(errno));
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Create a unique request ID
    char request_id[64];
    snprintf(request_id, sizeof(request_id), "%s_%s_%ld", 
             msg->username, filename, time(NULL));
    
    // Create request file
    char request_path[MAX_PATH];
    snprintf(request_path, sizeof(request_path), "data/requests/%s.req", request_id);
    
    FILE* fp = fopen(request_path, "w");
    if (!fp) {
        response->error_code = ERR_INTERNAL;
        snprintf(response->data, BUFFER_SIZE, "Failed to create access request: %s", strerror(errno));
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Write request data
    fprintf(fp, "filename=%s\n", filename);
    fprintf(fp, "requester=%s\n", msg->username);
    fprintf(fp, "owner=%s\n", info.owner);
    fprintf(fp, "permission=%d\n", permission);
    fprintf(fp, "request_time=%ld\n", (long)time(NULL));
    fprintf(fp, "pending=1\n");
    
    fclose(fp);
    
    response->error_code = SUCCESS;
    snprintf(response->data, BUFFER_SIZE, 
            "Access request for %s permission on '%s' has been sent to the owner (%s)",
            permission == PERM_READ ? "read" : "read/write", filename, info.owner);
            
    log_message("STORAGE_SERVER", "INFO", "Access request: %s requested %s access to %s", 
                msg->username, 
                permission == PERM_READ ? "read" : "read/write", 
                filename);
                
    pthread_mutex_unlock(&file_mutex);
}

// BONUS: View access requests for files owned by the current user
void handle_view_requests(Message* msg, Message* response) {
    pthread_mutex_lock(&file_mutex);
    
    // Create requests directory if it doesn't exist
    if (mkdir("data/requests", 0755) != 0 && errno != EEXIST) {
        response->error_code = ERR_INTERNAL;
        snprintf(response->data, BUFFER_SIZE, "Failed to access requests directory: %s", strerror(errno));
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Open requests directory
    DIR* dir = opendir("data/requests");
    if (!dir) {
        response->error_code = ERR_INTERNAL;
        snprintf(response->data, BUFFER_SIZE, "Failed to open requests directory: %s", strerror(errno));
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    char result[BUFFER_SIZE] = "";
    int pos = 0;
    int count = 0;
    
    // Add header
    pos = snprintf(result, BUFFER_SIZE, "Pending access requests for your files:\n");
    pos += snprintf(result + pos, BUFFER_SIZE - pos, "%-20s %-20s %-10s %-30s %s\n", 
                   "REQUEST ID", "FILENAME", "ACCESS", "REQUESTED BY", "TIME");
    pos += snprintf(result + pos, BUFFER_SIZE - pos, "%s\n", 
                   "---------------------------------------------------------------------");
    
    // Read directory entries
    struct dirent* entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        
        // Check if it's a request file
        if (strstr(entry->d_name, ".req") == NULL) {
            continue;
        }
        
        // Build full path to request file
        char request_path[MAX_PATH];
        snprintf(request_path, sizeof(request_path), "data/requests/%s", entry->d_name);
        
        // Read request file
        FILE* fp = fopen(request_path, "r");
        if (!fp) {
            continue;
        }
        
        char line[256];
        char filename[MAX_FILENAME] = "";
        char requester[MAX_USERNAME] = "";
        char owner[MAX_USERNAME] = "";
        int permission = 0;
        time_t request_time = 0;
        int pending = 0;
        
        while (fgets(line, sizeof(line), fp)) {
            line[strcspn(line, "\n")] = '\0';
            
            if (strncmp(line, "filename=", 9) == 0) {
                strncpy(filename, line + 9, MAX_FILENAME - 1);
            } else if (strncmp(line, "requester=", 10) == 0) {
                strncpy(requester, line + 10, MAX_USERNAME - 1);
            } else if (strncmp(line, "owner=", 6) == 0) {
                strncpy(owner, line + 6, MAX_USERNAME - 1);
            } else if (strncmp(line, "permission=", 11) == 0) {
                permission = atoi(line + 11);
            } else if (strncmp(line, "request_time=", 13) == 0) {
                request_time = (time_t)atol(line + 13);
            } else if (strncmp(line, "pending=", 7) == 0) {
                pending = atoi(line + 7);
            }
        }
        fclose(fp);
        
        // Only show pending requests for files owned by the current user
        if (pending && strcmp(owner, msg->username) == 0) {
            // Format time
            char time_str[64];
            struct tm* timeinfo = localtime(&request_time);
            strftime(time_str, sizeof(time_str), "%Y-%m-%d %H:%M:%S", timeinfo);
            
            // Extract request ID from filename
            char* req_id = strrchr(entry->d_name, '/');
            if (!req_id) req_id = entry->d_name;
            else req_id++;
            
            // Truncate .req extension
            char* dot = strrchr(req_id, '.');
            if (dot) *dot = '\0';
            
            // Add to result
            pos += snprintf(result + pos, BUFFER_SIZE - pos, "%-20s %-20s %-10s %-30s %s\n", 
                          req_id,
                          filename,
                          permission == PERM_READ ? "READ" : "WRITE",
                          requester,
                          time_str);
            count++;
        }
    }
    closedir(dir);
    
    if (count == 0) {
        strcpy(response->data, "No pending access requests found for your files");
    } else {
        // Add instructions for the owner
        pos += snprintf(result + pos, BUFFER_SIZE - pos, 
                       "\nUse 'APPROVEREQUEST <request_id>' to grant access\n"
                       "Use 'DENYREQUEST <request_id>' to deny access");
        strncpy(response->data, result, BUFFER_SIZE - 1);
        response->data[BUFFER_SIZE - 1] = '\0';
    }
    
    response->error_code = SUCCESS;
    log_message("STORAGE_SERVER", "INFO", "Viewed %d access requests by %s", 
                count, msg->username);
                
    pthread_mutex_unlock(&file_mutex);
}

// BONUS: Approve an access request
void handle_approve_request(Message* msg, Message* response) {
    pthread_mutex_lock(&file_mutex);
    
    char request_id[256];
    strncpy(request_id, msg->data, sizeof(request_id) - 1);
    request_id[sizeof(request_id) - 1] = '\0';
    
    // Build request file path
    char request_path[MAX_PATH];
    snprintf(request_path, sizeof(request_path), "data/requests/%s.req", request_id);
    
    // Check if request exists
    if (access(request_path, F_OK) != 0) {
        response->error_code = ERR_FILE_NOT_FOUND;
        snprintf(response->data, BUFFER_SIZE, "Request not found: %s", request_id);
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Read request file
    FILE* fp = fopen(request_path, "r");
    if (!fp) {
        response->error_code = ERR_INTERNAL;
        snprintf(response->data, BUFFER_SIZE, "Failed to read request: %s", strerror(errno));
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    char line[256];
    char filename[MAX_FILENAME] = "";
    char requester[MAX_USERNAME] = "";
    char owner[MAX_USERNAME] = "";
    int permission = 0;
    int pending = 0;
    
    while (fgets(line, sizeof(line), fp)) {
        line[strcspn(line, "\n")] = '\0';
        
        if (strncmp(line, "filename=", 9) == 0) {
            strncpy(filename, line + 9, MAX_FILENAME - 1);
        } else if (strncmp(line, "requester=", 10) == 0) {
            strncpy(requester, line + 10, MAX_USERNAME - 1);
        } else if (strncmp(line, "owner=", 6) == 0) {
            strncpy(owner, line + 6, MAX_USERNAME - 1);
        } else if (strncmp(line, "permission=", 11) == 0) {
            permission = atoi(line + 11);
        } else if (strncmp(line, "pending=", 8) == 0) {
            pending = atoi(line + 8);
        }
    }
    fclose(fp);
    
    // Check if request is still pending
    if (!pending) {
        response->error_code = ERR_INTERNAL;
        strcpy(response->data, "This request has already been processed");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Check if current user is the owner
    if (strcmp(owner, msg->username) != 0) {
        response->error_code = ERR_PERMISSION_DENIED;
        strcpy(response->data, "Only the file owner can approve access requests");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Load file metadata
    FileInfo info;
    ACLEntry acl[MAX_ACL_ENTRIES];
    int acl_count = 0;
    
    if (load_metadata(filename, &info, acl, &acl_count) != 0) {
        response->error_code = ERR_FILE_NOT_FOUND;
        snprintf(response->data, BUFFER_SIZE, "File not found: %s", filename);
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Check if user already has an ACL entry
    int user_found = 0;
    for (int i = 0; i < acl_count; i++) {
        if (strcmp(acl[i].username, requester) == 0) {
            // Update existing permission
            acl[i].permission |= permission;
            user_found = 1;
            break;
        }
    }
    
    // Add new ACL entry if user doesn't have one
    if (!user_found && acl_count < MAX_ACL_ENTRIES) {
        strncpy(acl[acl_count].username, requester, MAX_USERNAME - 1);
        acl[acl_count].permission = permission;
        acl_count++;
    } else if (acl_count >= MAX_ACL_ENTRIES) {
        response->error_code = ERR_INTERNAL;
        strcpy(response->data, "Maximum number of ACL entries reached");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Save updated metadata
    if (save_metadata(filename, &info, acl, acl_count) != 0) {
        response->error_code = ERR_INTERNAL;
        strcpy(response->data, "Failed to update file permissions");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Mark request as processed
    fp = fopen(request_path, "a");
    if (fp) {
        fprintf(fp, "pending=0\n");
        fclose(fp);
    }
    
    response->error_code = SUCCESS;
    snprintf(response->data, BUFFER_SIZE, 
            "Granted %s %s access to file '%s'",
            requester,
            permission == PERM_READ ? "read" : "read/write",
            filename);
            
    log_message("STORAGE_SERVER", "INFO", "Access approved: %s granted %s access to %s by %s", 
                requester,
                permission == PERM_READ ? "read" : "read/write",
                filename,
                msg->username);
                
    pthread_mutex_unlock(&file_mutex);
}

// BONUS: Deny an access request
void handle_deny_request(Message* msg, Message* response) {
    pthread_mutex_lock(&file_mutex);
    
    char request_id[256];
    strncpy(request_id, msg->data, sizeof(request_id) - 1);
    request_id[sizeof(request_id) - 1] = '\0';
    
    // Build request file path
    char request_path[MAX_PATH];
    snprintf(request_path, sizeof(request_path), "data/requests/%s.req", request_id);
    
    // Check if request exists
    if (access(request_path, F_OK) != 0) {
        response->error_code = ERR_FILE_NOT_FOUND;
        snprintf(response->data, BUFFER_SIZE, "Request not found: %s", request_id);
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Read request file to get owner
    FILE* fp = fopen(request_path, "r");
    if (!fp) {
        response->error_code = ERR_INTERNAL;
        snprintf(response->data, BUFFER_SIZE, "Failed to read request: %s", strerror(errno));
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    char line[256];
    char filename[MAX_FILENAME] = "";
    char requester[MAX_USERNAME] = "";
    char owner[MAX_USERNAME] = "";
    int pending = 0;
    
    while (fgets(line, sizeof(line), fp)) {
        line[strcspn(line, "\n")] = '\0';
        
        if (strncmp(line, "filename=", 9) == 0) {
            strncpy(filename, line + 9, MAX_FILENAME - 1);
        } else if (strncmp(line, "requester=", 10) == 0) {
            strncpy(requester, line + 10, MAX_USERNAME - 1);
        } else if (strncmp(line, "owner=", 6) == 0) {
            strncpy(owner, line + 6, MAX_USERNAME - 1);
        } else if (strncmp(line, "pending=", 8) == 0) {
            pending = atoi(line + 8);
        }
    }
    fclose(fp);
    
    // Check if request is still pending
    if (!pending) {
        response->error_code = ERR_INTERNAL;
        strcpy(response->data, "This request has already been processed");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Check if current user is the owner
    if (strcmp(owner, msg->username) != 0) {
        response->error_code = ERR_PERMISSION_DENIED;
        strcpy(response->data, "Only the file owner can deny access requests");
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Mark request as processed
    fp = fopen(request_path, "a");
    if (fp) {
        fprintf(fp, "pending=0\n");
        fclose(fp);
    }
    
    response->error_code = SUCCESS;
    snprintf(response->data, BUFFER_SIZE, 
            "Access request from '%s' for file '%s' has been denied",
            requester, filename);
            
    log_message("STORAGE_SERVER", "INFO", "Access denied: %s denied access to %s for %s", 
                msg->username, filename, requester);
                
    pthread_mutex_unlock(&file_mutex);
}

void* handle_ss_client(void* arg) {
    int client_socket = *(int*)arg;
    free(arg);
    
    Message msg, response;
    
    while (running) {
        memset(&msg, 0, sizeof(Message));
        memset(&response, 0, sizeof(Message));
        
        if (receive_message(client_socket, &msg) < 0) {
            break;
        }
        
        response.msg_type = MSG_RESPONSE;
        
        switch (msg.command) {
            case CMD_CREATE:
                handle_create_file(&msg, &response);
                break;
            case CMD_READ:
                handle_read_file(&msg, &response);
                break;
            case CMD_WRITE_COMMIT:
                handle_write_commit(&msg, &response);
                break;
            case CMD_VALIDATE_SENTENCE:
                handle_validate_sentence(&msg, &response);
                break;
            case CMD_DELETE:
                handle_delete_file(&msg, &response);
                break;
            case CMD_UNDO:
                handle_undo(&msg, &response);
                break;
            case CMD_COPY:
                handle_copy(&msg, &response);
                break;
            case CMD_FILEINFO:
                handle_fileinfo(&msg, &response);
                break;
            case CMD_INFO:
                handle_info(&msg, &response);
                break;
            case CMD_STREAM:
                handle_stream(&msg, &response);
                break;
            case CMD_ADDACCESS:
                handle_add_access(&msg, &response);
                break;
            case CMD_REMACCESS:
                handle_rem_access(&msg, &response);
                break;
            case CMD_CREATEFOLDER:
                handle_create_folder(&msg, &response);
                break;
            case CMD_MOVE:
                handle_move_file(&msg, &response);
                break;
            case CMD_VIEWFOLDER:
                handle_view_folder(&msg, &response);
                break;
            case CMD_CHECKPOINT:
                handle_checkpoint(&msg, &response);
                break;
            case CMD_VIEWCHECKPOINT:
                handle_view_checkpoint(&msg, &response);
                break;
            case CMD_REVERT:
                handle_revert_checkpoint(&msg, &response);
                break;
            case CMD_LISTCHECKPOINTS:
                handle_list_checkpoints(&msg, &response);
                break;
            case CMD_REQUESTACCESS:
                handle_request_access(&msg, &response);
                break;
            case CMD_VIEWREQUESTS:
                handle_view_requests(&msg, &response);
                break;
            case CMD_APPROVEREQUEST:
                handle_approve_request(&msg, &response);
                break;
            case CMD_DENYREQUEST:
                handle_deny_request(&msg, &response);
                break;
            default:
                response.error_code = ERR_INVALID_COMMAND;
        }
        
        send_message(client_socket, &response);
    }
    
    close(client_socket);
    return NULL;
}

int main() {
    signal(SIGINT, signal_handler_ss);
    signal(SIGTERM, signal_handler_ss);
    
    pthread_mutex_init(&file_mutex, NULL);
    
    // Create required directories
    mkdir("data", 0755);
    mkdir("data/files", 0755);
    mkdir("data/metadata", 0755);
    mkdir("data/undo", 0755);
    mkdir("data/checkpoints", 0755);
    mkdir("data/requests", 0755);
    mkdir("logs", 0755);
    
    log_message("STORAGE_SERVER", "INFO", "Storage Server %s starting", SS_ID);
    
    // Register with Name Server
    register_with_nm();
    
    // Start heartbeat thread
    pthread_t hb_thread;
    pthread_create(&hb_thread, NULL, heartbeat_thread, NULL);
    pthread_detach(hb_thread);
    
    // Start client server
    client_server_socket = socket(AF_INET, SOCK_STREAM, 0);
    if (client_server_socket < 0) {
        log_message("STORAGE_SERVER", "ERROR", "Failed to create socket");
        return 1;
    }
    
    int opt = 1;
    setsockopt(client_server_socket, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    
    struct sockaddr_in server_addr;
    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family = AF_INET;
    server_addr.sin_addr.s_addr = INADDR_ANY;
    server_addr.sin_port = htons(SS_CLIENT_PORT);
    
    if (bind(client_server_socket, (struct sockaddr*)&server_addr, sizeof(server_addr)) < 0) {
        log_message("STORAGE_SERVER", "ERROR", "Failed to bind: %s", strerror(errno));
        return 1;
    }
    
    if (listen(client_server_socket, MAX_CLIENTS) < 0) {
        log_message("STORAGE_SERVER", "ERROR", "Failed to listen: %s", strerror(errno));
        return 1;
    }
    
    log_message("STORAGE_SERVER", "INFO", "Storage Server listening on port %d", SS_CLIENT_PORT);
    printf("Storage Server %s started on port %d\n", SS_ID, SS_CLIENT_PORT);
    
    while (running) {
        struct sockaddr_in client_addr;
        socklen_t client_len = sizeof(client_addr);
        
        int* client_socket = malloc(sizeof(int));
        *client_socket = accept(client_server_socket, (struct sockaddr*)&client_addr, &client_len);
        
        if (*client_socket < 0) {
            if (running) {
                log_message("STORAGE_SERVER", "ERROR", "Accept failed");
            }
            free(client_socket);
            continue;
        }
        
        log_message("STORAGE_SERVER", "INFO", "Client connected from %s:%d",
                   inet_ntoa(client_addr.sin_addr), ntohs(client_addr.sin_port));
        
        pthread_t thread;
        pthread_create(&thread, NULL, handle_ss_client, client_socket);
        pthread_detach(thread);
    }
    
    cleanup_ss();
    return 0;
}
