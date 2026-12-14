spin_lock_irqsave(&semaforo.state_lock, flags);
was_running = semaforo.running;
semaforo.running = false;          /* o callback não rearma mais */
spin_unlock_irqrestore(&semaforo.state_lock, flags);

if (was_running)
	/* espera o callback terminar, já sem o spinlock */
	timer_delete_sync(&semaforo.timer);
