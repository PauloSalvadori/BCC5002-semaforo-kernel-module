#define SEMAFORO_IOC_MAGIC 'S'

struct semaforo_duracoes {
	__u32 verde;
	__u32 amarelo;
	__u32 vermelho;
	__u32 reservado; /* deve ser 0 */
};

#define SEMAFORO_IOC_SET_DURACOES _IOW(SEMAFORO_IOC_MAGIC, 1, struct semaforo_duracoes)
#define SEMAFORO_IOC_GET_DURACOES _IOR(SEMAFORO_IOC_MAGIC, 2, struct semaforo_duracoes)
#define SEMAFORO_IOC_CONTROLE     _IOW(SEMAFORO_IOC_MAGIC, 3, __u32)
#define SEMAFORO_IOC_GET_STATUS   _IOR(SEMAFORO_IOC_MAGIC, 4, struct semaforo_status)
#define SEMAFORO_IOC_ZERAR_STATS  _IO(SEMAFORO_IOC_MAGIC, 5)
