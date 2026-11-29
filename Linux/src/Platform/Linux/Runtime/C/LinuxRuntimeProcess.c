// Child processes of the linux-x64 runtime.
//
// __nativesharp_process_run(executable, commandLine, outputPath) starts a program, sends its standard
// output and standard error to one file (created or truncated) and waits for it without a time limit,
// like the Win64 runtime. The command line is split with the rules of CommandLineToArgvW so the same
// NativeSharp code builds the same argument vector on both targets. An empty executable runs the first
// argument, searched in PATH. Standard input of the child is /dev/null, the counterpart of the absent
// input handle on Win64.
//
// The result is the exit code of the child, 128 + the signal number when a signal ended it, or -1 when
// the output file cannot be opened or the program cannot be started.

#define _GNU_SOURCE
#include "LinuxRuntime.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

typedef struct NsrtArgumentVector
{
    char** values;
    size_t count;
    size_t capacity;
} NsrtArgumentVector;

static bool nsrt_is_blank(char character)
{
    if (character == ' ')
    {
        return true;
    }
    return character == '\t';
}

static bool nsrt_vector_append(NsrtArgumentVector* vector, char* value)
{
    if (vector->count + 1 >= vector->capacity)
    {
        size_t capacity = vector->capacity * 2;
        if (capacity < 8)
        {
            capacity = 8;
        }
        char** grown = (char**)realloc(vector->values, capacity * sizeof(char*));
        if (grown == NULL)
        {
            return false;
        }
        vector->values = grown;
        vector->capacity = capacity;
    }
    vector->values[vector->count] = value;
    vector->count = vector->count + 1;
    vector->values[vector->count] = NULL;
    return true;
}

static void nsrt_vector_release(NsrtArgumentVector* vector)
{
    for (size_t index = 0; index < vector->count; ++index)
    {
        free(vector->values[index]);
    }
    free(vector->values);
}

// Appends count backslashes to an argument under construction.
static size_t nsrt_put_backslashes(char* argument, size_t length, size_t count)
{
    for (size_t index = 0; index < count; ++index)
    {
        argument[length] = '\\';
        length = length + 1;
    }
    return length;
}

// Splits text with the CommandLineToArgvW rules: blanks separate arguments outside quotes, a quote
// toggles quoting, 2n backslashes before a quote give n backslashes and a toggling quote, 2n + 1 give
// n backslashes and a literal quote, other backslashes are literal, and "" inside quotes gives one
// literal quote.
static bool nsrt_split_command_line(const char* text, NsrtArgumentVector* vector)
{
    size_t textLength = strlen(text);
    size_t index = 0;
    for (;;)
    {
        while (nsrt_is_blank(text[index]))
        {
            index = index + 1;
        }
        if (text[index] == 0)
        {
            return true;
        }
        char* argument = (char*)malloc(textLength + 1);
        if (argument == NULL)
        {
            return false;
        }
        size_t length = 0;
        bool quoted = false;
        for (;;)
        {
            char character = text[index];
            if (character == 0)
            {
                break;
            }
            if (!quoted)
            {
                if (nsrt_is_blank(character))
                {
                    break;
                }
            }
            if (character == '\\')
            {
                size_t backslashes = 0;
                while (text[index] == '\\')
                {
                    backslashes = backslashes + 1;
                    index = index + 1;
                }
                if (text[index] != '"')
                {
                    length = nsrt_put_backslashes(argument, length, backslashes);
                    continue;
                }
                length = nsrt_put_backslashes(argument, length, backslashes / 2);
                if (backslashes % 2 == 1)
                {
                    argument[length] = '"';
                    length = length + 1;
                    index = index + 1;
                }
                continue;
            }
            if (character == '"')
            {
                index = index + 1;
                if (quoted)
                {
                    if (text[index] == '"')
                    {
                        argument[length] = '"';
                        length = length + 1;
                        index = index + 1;
                        continue;
                    }
                }
                quoted = !quoted;
                continue;
            }
            argument[length] = character;
            length = length + 1;
            index = index + 1;
        }
        argument[length] = 0;
        if (!nsrt_vector_append(vector, argument))
        {
            free(argument);
            return false;
        }
    }
}

static int32_t nsrt_wait_for_child(pid_t child)
{
    int status = 0;
    for (;;)
    {
        pid_t result = waitpid(child, &status, 0);
        if (result == child)
        {
            break;
        }
        if (errno != EINTR)
        {
            return -1;
        }
    }
    if (WIFEXITED(status))
    {
        return WEXITSTATUS(status);
    }
    if (WIFSIGNALED(status))
    {
        return 128 + WTERMSIG(status);
    }
    return -1;
}

static int32_t nsrt_spawn(const char* executable, char** arguments, int output)
{
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attributes;
    if (posix_spawn_file_actions_init(&actions) != 0)
    {
        return -1;
    }
    if (posix_spawnattr_init(&attributes) != 0)
    {
        posix_spawn_file_actions_destroy(&actions);
        return -1;
    }
    sigset_t defaults;
    sigemptyset(&defaults);
    sigaddset(&defaults, SIGPIPE);
    posix_spawnattr_setsigdefault(&attributes, &defaults);
    posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETSIGDEF);
    posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&actions, output, STDOUT_FILENO);
    posix_spawn_file_actions_adddup2(&actions, output, STDERR_FILENO);
    pid_t child = 0;
    int result = 0;
    if (executable[0] == 0)
    {
        result = posix_spawnp(&child, arguments[0], &actions, &attributes, arguments, environ);
    }
    else
    {
        result = posix_spawn(&child, executable, &actions, &attributes, arguments, environ);
    }
    posix_spawnattr_destroy(&attributes);
    posix_spawn_file_actions_destroy(&actions);
    if (result != 0)
    {
        return -1;
    }
    return nsrt_wait_for_child(child);
}

static int32_t nsrt_run_process(const char* executable, const char* commandLine, const char* outputPath)
{
    NsrtArgumentVector arguments = {NULL, 0, 0};
    if (!nsrt_split_command_line(commandLine, &arguments))
    {
        nsrt_vector_release(&arguments);
        return -1;
    }
    if (arguments.count == 0)
    {
        char* name = strdup(executable);
        if (name == NULL)
        {
            return -1;
        }
        if (!nsrt_vector_append(&arguments, name))
        {
            free(name);
            nsrt_vector_release(&arguments);
            return -1;
        }
    }
    int output = open(outputPath, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
    if (output < 0)
    {
        nsrt_vector_release(&arguments);
        return -1;
    }
    int32_t result = -1;
    if (arguments.values[0][0] != 0)
    {
        result = nsrt_spawn(executable, arguments.values, output);
    }
    close(output);
    nsrt_vector_release(&arguments);
    return result;
}

int32_t __nativesharp_process_run(void* executable, void* commandLine, void* outputPath)
{
    char* executableText = nsrt_new_cstring(executable);
    char* commandLineText = nsrt_new_cstring(commandLine);
    char* outputPathText = nsrt_new_cstring(outputPath);
    int32_t result = -1;
    bool ready = executableText != NULL;
    if (commandLineText == NULL)
    {
        ready = false;
    }
    if (outputPathText == NULL)
    {
        ready = false;
    }
    if (ready)
    {
        result = nsrt_run_process(executableText, commandLineText, outputPathText);
    }
    free(executableText);
    free(commandLineText);
    free(outputPathText);
    return result;
}
