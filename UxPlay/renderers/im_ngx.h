/*
 * Infinite Mirror - the parameter block of NVIDIA NGX, as the driver implements it.
 *
 * The object lives in the driver (_nvngx.dll) and is used through its virtual functions. Microsoft's compiler lays
 * overloaded virtual functions out in reverse order of declaration; GCC keeps the order: so they are declared here
 * already reversed. im_dlssnr.cpp checks the layout with a write and a read before trusting it.
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation; either version 3 of the
 * License, or (at your option) any later version.
 */

#ifndef IM_NGX_H
#define IM_NGX_H

struct ID3D12Resource;
struct ID3D11Resource;

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wnon-virtual-dtor"
class NgxParameters {
public:
    virtual void Set (const char *name, void *value) = 0;
    virtual void Set (const char *name, ID3D12Resource *value) = 0;
    virtual void Set (const char *name, ID3D11Resource *value) = 0;
    virtual void Set (const char *name, int value) = 0;
    virtual void Set (const char *name, unsigned value) = 0;
    virtual void Set (const char *name, double value) = 0;
    virtual void Set (const char *name, float value) = 0;
    virtual void Set (const char *name, unsigned long long value) = 0;
    /* 1 = found */
    virtual unsigned Get (const char *name, void **value) const = 0;
    virtual unsigned Get (const char *name, ID3D12Resource **value) const = 0;
    virtual unsigned Get (const char *name, ID3D11Resource **value) const = 0;
    virtual unsigned Get (const char *name, int *value) const = 0;
    virtual unsigned Get (const char *name, unsigned *value) const = 0;
    virtual unsigned Get (const char *name, double *value) const = 0;
    virtual unsigned Get (const char *name, float *value) const = 0;
    virtual unsigned Get (const char *name, unsigned long long *value) const = 0;
    virtual void Reset () = 0;
};
#pragma GCC diagnostic pop

#endif
