#include "canlite/status.h"

const char *cl_status_str(cl_status_t s) {
    switch (s) {
    case CL_AGAIN:
        return "CL_AGAIN";
    case CL_OK:
        return "CL_OK";
    case CL_ERR_ARG:
        return "CL_ERR_ARG";
    case CL_ERR_RANGE:
        return "CL_ERR_RANGE";
    case CL_ERR_TRUNC:
        return "CL_ERR_TRUNC";
    case CL_ERR_STUFF:
        return "CL_ERR_STUFF";
    case CL_ERR_CRC:
        return "CL_ERR_CRC";
    case CL_ERR_FORM:
        return "CL_ERR_FORM";
    case CL_ERR_BUSY:
        return "CL_ERR_BUSY";
    case CL_ERR_TIMEOUT:
        return "CL_ERR_TIMEOUT";
    case CL_ERR_NACK_ADDR:
        return "CL_ERR_NACK_ADDR";
    case CL_ERR_NACK_DATA:
        return "CL_ERR_NACK_DATA";
    case CL_ERR_ARB_LOST:
        return "CL_ERR_ARB_LOST";
    case CL_ERR_OVERFLOW:
        return "CL_ERR_OVERFLOW";
    case CL_ERR_SEQ:
        return "CL_ERR_SEQ";
    case CL_ERR_STATE:
        return "CL_ERR_STATE";
    case CL_ERR_BUS_OFF:
        return "CL_ERR_BUS_OFF";
    case CL_ERR_NO_ACK:
        return "CL_ERR_NO_ACK";
    case CL_ERR_DEVICE:
        return "CL_ERR_DEVICE";
    default:
        return "CL_UNKNOWN";
    }
}
