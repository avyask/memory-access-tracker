# Memory Access Pattern Tracker

This project is part of coursework for **CS 5565 - Advanced Linux Kernel Programming** at Virginia Tech ([Project Specification](https://people.cs.vt.edu/huaicheng/lkp-sp25/proj/p3/))

The goal of this assignment is to track memory access patterns of a userspace programs through a **kernel module** that tracks page access frequency.

---

## Project Structure

| File | Description |
|------|--------------|
| **memalloc.c** | A user-space program that allocates a **1GB memory region**. It writes the virtual address of the allocated block to the kernel module’s `/proc` file. The program also simulates different memory access patterns:<br>- Reads all pages in **[0, 256MB]** sequentially and continuously as fast as possible.<br>- Reads all pages in **[256MB, 512MB]** every 1 ms to replicate a slower access region. |
| **page-walker-kmod.c** | A Linux **kernel module** that spawns two kernel threads:<br>- **scanner kthread:** Periodically scans the **access (A) bit** of all 4KB pages in the 1GB buffer and aggregates access counts every **100 ms**.<br>- **logger kthread:** Access frequency data is periodically logged to kernel log every 1s using `printk`, viewable via `dmesg` or `/var/log/kern.log`. |
| **helper.c** | A collection of helper functions derived from [MoatLab’s LeapIO project](https://github.com/MoatLab/LeapIO/blob/master/Runtime/pagemap.c). |

---


## Build and Run Instructions

### 1. Compile and Insert the Kernel Module
```bash
make
sudo insmod page-walker-kmod.ko
```

### 2. Run the User-Space Program
```bash
gcc memalloc.c -o memalloc
sudo ./memalloc
```

### 3. View Kernel Logs
```bash
dmesg | tail -n 50
```

### 4. Remove the Module When Done
```bash
sudo rmmod page-walker-kmod
```

## Key Concepts

- Virtual-to-physical page mapping  
- Walking page table in the Linux kernel  
- Access bit (A-bit) scanning  
- Kernel threading and synchronization  
- User-kernel communication through `/proc`
