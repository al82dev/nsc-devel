// Files, directories and paths of the linux-x64 runtime. Paths and names are UTF-8 on both sides, so
// they cross the boundary unchanged. Failures collapse to the same inert results as on Win64: empty
// strings and arrays, false, 0 or -1, as each function documents.

#define _GNU_SOURCE
#include "LinuxRuntime.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define NSRT_COPY_BUFFER_SIZE 65536

static bool nsrt_stat_path(const void* path, struct stat* information)
{
    char* pathText = nsrt_new_cstring(path);
    if (pathText == NULL)
    {
        return false;
    }
    int result = stat(pathText, information);
    free(pathText);
    return result == 0;
}

bool __nativesharp_file_exists(void* path)
{
    struct stat information;
    if (!nsrt_stat_path(path, &information))
    {
        return false;
    }
    return !S_ISDIR(information.st_mode);
}

bool __nativesharp_directory_exists(void* path)
{
    struct stat information;
    if (!nsrt_stat_path(path, &information))
    {
        return false;
    }
    return S_ISDIR(information.st_mode);
}

void __nativesharp_file_delete(void* path)
{
    char* pathText = nsrt_new_cstring(path);
    if (pathText == NULL)
    {
        return;
    }
    unlink(pathText);
    free(pathText);
}

void __nativesharp_directory_create(void* path)
{
    char* pathText = nsrt_new_cstring(path);
    if (pathText == NULL)
    {
        return;
    }
    mkdir(pathText, 0777);
    free(pathText);
}

// Only an empty directory is removed, like RemoveDirectory.
void __nativesharp_directory_delete(void* path)
{
    char* pathText = nsrt_new_cstring(path);
    if (pathText == NULL)
    {
        return;
    }
    rmdir(pathText);
    free(pathText);
}

// Opens an existing regular file for reading. A directory is refused, as CreateFile refuses it.
static int nsrt_open_regular_file(const void* path, int64_t* size)
{
    char* pathText = nsrt_new_cstring(path);
    if (pathText == NULL)
    {
        return -1;
    }
    int descriptor = open(pathText, O_RDONLY | O_CLOEXEC);
    free(pathText);
    if (descriptor < 0)
    {
        return -1;
    }
    struct stat information;
    if (fstat(descriptor, &information) != 0)
    {
        close(descriptor);
        return -1;
    }
    if (S_ISDIR(information.st_mode))
    {
        close(descriptor);
        return -1;
    }
    *size = (int64_t)information.st_size;
    return descriptor;
}

// Reads up to count bytes and returns how many were read before the end of the file or an error.
static int64_t nsrt_read_up_to(int descriptor, char* destination, int64_t count)
{
    int64_t total = 0;
    while (total < count)
    {
        ssize_t result = read(descriptor, destination + total, (size_t)(count - total));
        if (result < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            break;
        }
        if (result == 0)
        {
            break;
        }
        total += result;
    }
    return total;
}

// Strings and byte arrays share one layout, so one reader serves ReadAllText and ReadAllBytes.
static void* nsrt_read_whole_file(void* path)
{
    int64_t size = 0;
    int descriptor = nsrt_open_regular_file(path, &size);
    if (descriptor < 0)
    {
        return nsrt_new_empty_value();
    }
    char* result = (char*)__nativesharp_alloc(8 + size + 1);
    if (result == NULL)
    {
        close(descriptor);
        return NULL;
    }
    int64_t read = nsrt_read_up_to(descriptor, result + 8, size);
    close(descriptor);
    *(int64_t*)result = read;
    return result;
}

void* __nativesharp_file_read_all_text(void* path)
{
    return nsrt_read_whole_file(path);
}

void* __nativesharp_file_read_all_bytes(void* path)
{
    return nsrt_read_whole_file(path);
}

// Size in bytes, or -1 when the file cannot be opened; 0 is the size of an empty file.
int64_t __nativesharp_file_get_size(void* path)
{
    int64_t size = 0;
    int descriptor = nsrt_open_regular_file(path, &size);
    if (descriptor < 0)
    {
        return -1;
    }
    close(descriptor);
    return size;
}

// Reads at most the capacity of destination and returns the bytes read; 0 when the file cannot be
// opened.
int32_t __nativesharp_file_read_bytes(void* path, void* destination)
{
    int64_t size = 0;
    int descriptor = nsrt_open_regular_file(path, &size);
    if (descriptor < 0)
    {
        return 0;
    }
    int64_t capacity = nsrt_length(destination);
    int64_t count = size;
    if (capacity < count)
    {
        count = capacity;
    }
    int64_t read = nsrt_read_up_to(descriptor, (char*)destination + 8, count);
    close(descriptor);
    return (int32_t)read;
}

static int nsrt_open_for_writing(const void* path, int flags)
{
    char* pathText = nsrt_new_cstring(path);
    if (pathText == NULL)
    {
        return -1;
    }
    int descriptor = open(pathText, O_WRONLY | O_CREAT | O_CLOEXEC | flags, 0666);
    free(pathText);
    return descriptor;
}

// Replaces the file with count bytes of data, clamped to the array length. True only when every byte
// was written.
bool __nativesharp_file_write_all_bytes(void* path, void* data, int32_t count)
{
    int descriptor = nsrt_open_for_writing(path, O_TRUNC);
    if (descriptor < 0)
    {
        return false;
    }
    int64_t length = nsrt_length(data);
    int64_t requested = count;
    if (requested < 0)
    {
        requested = 0;
    }
    if (requested > length)
    {
        requested = length;
    }
    bool written = true;
    if (requested > 0)
    {
        written = nsrt_write_all(descriptor, nsrt_bytes(data), (size_t)requested);
    }
    int closed = close(descriptor);
    if (closed != 0)
    {
        return false;
    }
    return written;
}

static void nsrt_write_text(void* path, void* content, int flags)
{
    int descriptor = nsrt_open_for_writing(path, flags);
    if (descriptor < 0)
    {
        return;
    }
    if (content != NULL)
    {
        nsrt_write_all(descriptor, nsrt_bytes(content), (size_t)nsrt_length(content));
    }
    close(descriptor);
}

void __nativesharp_file_write_all_text(void* path, void* content)
{
    nsrt_write_text(path, content, O_TRUNC);
}

void __nativesharp_file_append_all_text(void* path, void* content)
{
    nsrt_write_text(path, content, O_APPEND);
}

static size_t nsrt_skip_separators(const char* text, size_t index, size_t end)
{
    for (; index < end; ++index)
    {
        if (text[index] != '/')
        {
            break;
        }
    }
    return index;
}

static size_t nsrt_find_separator(const char* text, size_t index, size_t end)
{
    for (; index < end; ++index)
    {
        if (text[index] == '/')
        {
            break;
        }
    }
    return index;
}

static bool nsrt_segment_equals(const char* segment, size_t length, const char* expected)
{
    if (strlen(expected) != length)
    {
        return false;
    }
    return memcmp(segment, expected, length) == 0;
}

// Removes the last "/name" of a path being built; the root stays empty.
static size_t nsrt_remove_last_segment(const char* path, size_t length)
{
    while (length > 0)
    {
        length = length - 1;
        if (path[length] == '/')
        {
            break;
        }
    }
    return length;
}

// Lexical resolution against the current directory, like GetFullPathName: "." and ".." segments and
// repeated separators are removed, existence is not checked and a trailing separator is kept. An empty
// path fails and gives an empty string.
void* __nativesharp_path_get_full_path(void* path)
{
    int64_t length = nsrt_length(path);
    if (length == 0)
    {
        return nsrt_new_empty_value();
    }
    const char* bytes = nsrt_bytes(path);
    char* base = NULL;
    if (bytes[0] != '/')
    {
        base = getcwd(NULL, 0);
        if (base == NULL)
        {
            return nsrt_new_empty_value();
        }
    }
    size_t baseLength = 0;
    if (base != NULL)
    {
        baseLength = strlen(base);
    }
    size_t combinedLength = baseLength + 1 + (size_t)length;
    char* combined = (char*)malloc(combinedLength + 1);
    if (combined == NULL)
    {
        free(base);
        return nsrt_new_empty_value();
    }
    char* result = (char*)malloc(combinedLength + 2);
    if (result == NULL)
    {
        free(base);
        free(combined);
        return nsrt_new_empty_value();
    }
    size_t position = 0;
    if (base != NULL)
    {
        memcpy(combined, base, baseLength);
        position = baseLength;
        combined[position] = '/';
        position = position + 1;
    }
    memcpy(combined + position, bytes, (size_t)length);
    position = position + (size_t)length;
    combined[position] = 0;
    free(base);

    bool trailingSeparator = bytes[length - 1] == '/';
    size_t resultLength = 0;
    size_t index = 0;
    while (index < position)
    {
        size_t segmentStart = nsrt_skip_separators(combined, index, position);
        index = nsrt_find_separator(combined, segmentStart, position);
        size_t segmentLength = index - segmentStart;
        if (segmentLength == 0)
        {
            continue;
        }
        if (nsrt_segment_equals(combined + segmentStart, segmentLength, "."))
        {
            continue;
        }
        if (nsrt_segment_equals(combined + segmentStart, segmentLength, ".."))
        {
            resultLength = nsrt_remove_last_segment(result, resultLength);
            continue;
        }
        result[resultLength] = '/';
        memcpy(result + resultLength + 1, combined + segmentStart, segmentLength);
        resultLength = resultLength + 1 + segmentLength;
    }
    if (resultLength == 0)
    {
        result[0] = '/';
        resultLength = 1;
    }
    else if (trailingSeparator)
    {
        result[resultLength] = '/';
        resultLength = resultLength + 1;
    }
    void* value = nsrt_new_string(result, (int64_t)resultLength);
    free(combined);
    free(result);
    return value;
}

static bool nsrt_copy_descriptor(int source, int destination)
{
    char* buffer = (char*)malloc(NSRT_COPY_BUFFER_SIZE);
    if (buffer == NULL)
    {
        return false;
    }
    bool succeeded = true;
    for (;;)
    {
        ssize_t count = read(source, buffer, NSRT_COPY_BUFFER_SIZE);
        if (count < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            succeeded = false;
            break;
        }
        if (count == 0)
        {
            break;
        }
        if (!nsrt_write_all(destination, buffer, (size_t)count))
        {
            succeeded = false;
            break;
        }
    }
    free(buffer);
    return succeeded;
}

// Copies a regular file with its permission bits. Without overwrite an existing destination makes the
// copy fail, like CopyFile with bFailIfExists.
static bool nsrt_copy_file(const char* source, const char* destination, bool overwrite)
{
    int input = open(source, O_RDONLY | O_CLOEXEC);
    if (input < 0)
    {
        return false;
    }
    struct stat information;
    if (fstat(input, &information) != 0)
    {
        close(input);
        return false;
    }
    if (S_ISDIR(information.st_mode))
    {
        close(input);
        return false;
    }
    int flags = O_WRONLY | O_CREAT | O_CLOEXEC | O_TRUNC;
    if (!overwrite)
    {
        flags = flags | O_EXCL;
    }
    int output = open(destination, flags, information.st_mode & 07777);
    if (output < 0)
    {
        close(input);
        return false;
    }
    bool copied = nsrt_copy_descriptor(input, output);
    close(input);
    if (fchmod(output, information.st_mode & 07777) != 0)
    {
        copied = false;
    }
    if (close(output) != 0)
    {
        copied = false;
    }
    return copied;
}

bool __nativesharp_file_copy(void* source, void* destination, bool overwrite)
{
    char* sourceText = nsrt_new_cstring(source);
    char* destinationText = nsrt_new_cstring(destination);
    bool copied = false;
    if (sourceText != NULL)
    {
        if (destinationText != NULL)
        {
            copied = nsrt_copy_file(sourceText, destinationText, overwrite);
        }
    }
    free(sourceText);
    free(destinationText);
    return copied;
}

// Moves a file or a directory. An existing destination makes the move fail, like MoveFile. A file moved
// to another file system is copied and the source removed; a directory cannot cross file systems.
static bool nsrt_move_path(const char* source, const char* destination)
{
    if (renameat2(AT_FDCWD, source, AT_FDCWD, destination, RENAME_NOREPLACE) == 0)
    {
        return true;
    }
    if (errno != EXDEV)
    {
        return false;
    }
    struct stat information;
    if (lstat(source, &information) != 0)
    {
        return false;
    }
    if (!S_ISREG(information.st_mode))
    {
        return false;
    }
    if (!nsrt_copy_file(source, destination, false))
    {
        return false;
    }
    return unlink(source) == 0;
}

bool __nativesharp_move_file(void* source, void* destination)
{
    char* sourceText = nsrt_new_cstring(source);
    char* destinationText = nsrt_new_cstring(destination);
    bool moved = false;
    if (sourceText != NULL)
    {
        if (destinationText != NULL)
        {
            moved = nsrt_move_path(sourceText, destinationText);
        }
    }
    free(sourceText);
    free(destinationText);
    return moved;
}

// Directory enumeration. "." and ".." are never reported. An entry is a directory when the path it
// names is one; a symbolic link is classified by its target, a dangling one counts as a file.
static bool nsrt_entry_is_directory(int directory, const struct dirent* entry)
{
    if (entry->d_type == DT_DIR)
    {
        return true;
    }
    if (entry->d_type != DT_LNK)
    {
        if (entry->d_type != DT_UNKNOWN)
        {
            return false;
        }
    }
    struct stat information;
    if (fstatat(directory, entry->d_name, &information, 0) != 0)
    {
        return false;
    }
    return S_ISDIR(information.st_mode);
}

static bool nsrt_entry_is_pseudo(const char* name)
{
    if (strcmp(name, ".") == 0)
    {
        return true;
    }
    return strcmp(name, "..") == 0;
}

static DIR* nsrt_open_directory(const void* path)
{
    char* pathText = nsrt_new_cstring(path);
    if (pathText == NULL)
    {
        return NULL;
    }
    DIR* directory = opendir(pathText);
    free(pathText);
    return directory;
}

static int32_t nsrt_count_entries(void* path, bool wantDirectories)
{
    DIR* directory = nsrt_open_directory(path);
    if (directory == NULL)
    {
        return 0;
    }
    int32_t count = 0;
    struct dirent* entry = readdir(directory);
    while (entry != NULL)
    {
        if (!nsrt_entry_is_pseudo(entry->d_name))
        {
            bool isDirectory = nsrt_entry_is_directory(dirfd(directory), entry);
            if (isDirectory == wantDirectories)
            {
                count = count + 1;
            }
        }
        entry = readdir(directory);
    }
    closedir(directory);
    return count;
}

static unsigned char nsrt_ascii_lower(unsigned char character)
{
    if (character < 'A')
    {
        return character;
    }
    if (character > 'Z')
    {
        return character;
    }
    return (unsigned char)(character + 32);
}

// Names are reported in ASCII case-insensitive order, ties broken by byte order, so a listing does not
// depend on the order the file system returns entries in. NTFS enumerates in a case-insensitive order
// as well.
static int nsrt_compare_names(const void* left, const void* right)
{
    const unsigned char* leftName = *(const unsigned char* const*)left;
    const unsigned char* rightName = *(const unsigned char* const*)right;
    size_t index = 0;
    for (;;)
    {
        unsigned char leftCharacter = nsrt_ascii_lower(leftName[index]);
        unsigned char rightCharacter = nsrt_ascii_lower(rightName[index]);
        if (leftCharacter != rightCharacter)
        {
            return (int)leftCharacter - (int)rightCharacter;
        }
        if (leftCharacter == 0)
        {
            break;
        }
        index = index + 1;
    }
    return strcmp((const char*)leftName, (const char*)rightName);
}

static void nsrt_free_names(char** names, size_t count)
{
    for (size_t index = 0; index < count; ++index)
    {
        free(names[index]);
    }
    free(names);
}

// Fills destination with the matching names, as many as fit, and returns how many were written.
static int32_t nsrt_list_entries(void* path, void* destination, bool wantDirectories)
{
    DIR* directory = nsrt_open_directory(path);
    if (directory == NULL)
    {
        return 0;
    }
    size_t capacity = 16;
    size_t count = 0;
    char** names = (char**)malloc(capacity * sizeof(char*));
    if (names == NULL)
    {
        closedir(directory);
        return 0;
    }
    struct dirent* entry = readdir(directory);
    while (entry != NULL)
    {
        bool matches = false;
        if (!nsrt_entry_is_pseudo(entry->d_name))
        {
            matches = nsrt_entry_is_directory(dirfd(directory), entry) == wantDirectories;
        }
        if (matches)
        {
            if (count == capacity)
            {
                capacity = capacity * 2;
                char** grown = (char**)realloc(names, capacity * sizeof(char*));
                if (grown == NULL)
                {
                    break;
                }
                names = grown;
            }
            char* name = strdup(entry->d_name);
            if (name == NULL)
            {
                break;
            }
            names[count] = name;
            count = count + 1;
        }
        entry = readdir(directory);
    }
    closedir(directory);
    qsort(names, count, sizeof(char*), nsrt_compare_names);
    int64_t writeCount = nsrt_length(destination);
    if ((size_t)writeCount > count)
    {
        writeCount = (int64_t)count;
    }
    int64_t written = 0;
    while (written < writeCount)
    {
        void* element = nsrt_new_string_from_cstring(names[written]);
        if (element == NULL)
        {
            break;
        }
        nsrt_store_reference(destination, written, element);
        written = written + 1;
    }
    nsrt_free_names(names, count);
    return (int32_t)written;
}

int32_t __nativesharp_directory_get_file_count(void* path)
{
    return nsrt_count_entries(path, false);
}

int32_t __nativesharp_directory_get_directory_count(void* path)
{
    return nsrt_count_entries(path, true);
}

int32_t __nativesharp_directory_get_files(void* path, void* destination)
{
    return nsrt_list_entries(path, destination, false);
}

int32_t __nativesharp_directory_get_directories(void* path, void* destination)
{
    return nsrt_list_entries(path, destination, true);
}
