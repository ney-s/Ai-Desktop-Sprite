#ifndef CORE_LOG_H
#define CORE_LOG_H

/* 追加写入本地日志文件（文档 4.7：ERROR / WARN / INFO / DEBUG） */
void Log_Write(const char *level, const char *fmt, ...);

#endif
